#include "GameApplication.h"
#include <Diagnostics/HardwareInfo.h>   // the player's graphics-card choice (Thema 337)
#include <chrono>
#include <cstdint>
#if defined(__APPLE__)
#include <TargetConditionals.h>
#include <dlfcn.h>   // iOS: the game's code is linked in, its exports are looked up in the app
#endif
#include "EmbeddedPakKey.h"
#include "CompiledBuildConfig.h"   // HEGameBuildConfig.h when the export compiled one in
#include <fstream>
#include <iterator>
#include <utility>
#include <Hpak/ProjectConfig.h>
#include <Application/AppIcon.h>       // the window icon the export generated
#include <Application/Autostart.h>     // …and the login entry Platform.App.setAutostart writes
#include <Application/GameBackendRules.h> // shared with the export dialog that writes config.json
#include <HorizonRendering/SkyNoise3D.h>   // the sky noise bake the constructor starts early
#ifdef __APPLE__
#include "AppMacMenu.h"                // the menu bar in the system bar (macOS)
#include "AppNotify.h"                 // …and the notification centre
#endif
#ifdef __linux__
#include <Platform/Process.h>          // notifyShow hands the text to notify-send
#endif
#include <Diagnostics/Logger.h>
#include <Diagnostics/Profiler.h>
#include <Diagnostics/StartupTimes.h>
#include <Diagnostics/GlobalState.h>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/CellPhysics.h>
#include <HorizonScene/UICursorSDL.h>
#include <HorizonScene/SceneSerializer.h>
#include <HorizonScene/SceneSystems.h>
#include <HorizonScene/ParticleSystem.h>   // the VFX quality's particle density
#include <HorizonScene/RvtLandscape.h>
#include <MaterialGraph/RvtSplit.h>   // matSetRvtEnabled
#include <HorizonScene/RootMotion.h>
#include <HorizonScene/SequenceSystem.h>
#include <HorizonScene/AudioSystem.h>
#include <HorizonScene/WorldWidgetSystem.h>
#include <HorizonRendering/WorldWidgetPlates.h>
#include <HorizonScene/CollisionSystem.h>
#include <HorizonScene/AnimationNotifySystem.h>
#include <HorizonScene/TimerSystem.h>
#include <HorizonScene/StorageEvents.h>
#include <HorizonScene/PlatformEvents.h>
#include <HorizonScene/AntiCheat/AntiCheatEvents.h>   // OnCheatDetected through every frontend
#include <HorizonScene/Net/NetEvents.h>               // the session's events, likewise
#include <HorizonScene/WidgetScriptEvents.h>           // the widgets' events, for Lua/Python
#include <DebugDraw/DebugDraw.h>     // DebugLine (HE::impl::debug drain)
#include <Hpak/ProjectExporter.h>    // sceneUuidForPath (packed scene lookup)
#include <Integrity/IntegrityProbe.h> // exe/dylib/pak hashes for the join check (anti-cheat plan §3.5)
#include <Platform/GameLayout.h>      // data/ and HorizonEngine/ beside the executable
#include <HorizonCode/HcCompiledLoader.h> // compiled HorizonCode classes (hybrid)
#include <HorizonCode/HcClassResolve.h>
#include "HorizonVersion.h"          // HE_VERSION_STRING (compiled-classes handshake)
#include <HorizonScene/ScriptContext.h>
#include <HorizonScene/HcWatchEvents.h>            // Scripting.HorizonCode.watchVariable delivery
#include <HorizonScene/ScriptApi.h>
#include <HorizonScene/EngineApi.h>
#include <HorizonScene/EnvironmentPush.h>      // makeEnvironmentSettings (shared with the editor)
#include <HorizonScene/WaterRipples.h>         // pushRipples: the water's rings, once per frame
#include <HorizonScene/FlyCameraController.h>  // free-fly camera (shared with the editor's PIE)
#include <HorizonScene/CameraRigController.h>  // first/third person rig (shared with the editor's PIE)
#include <HorizonScene/TransformHierarchy.h>   // worldPositionOf — the camera position fed to tickWorld
#include <HorizonScene/FloatingOrigin.h>
#include <HorizonScene/LandscapeCellRegions.h> // the region gate for the entity cells of a tile landscape
#include <Scripting/ScriptTypes.h>
#include <HorizonScene/Components/CameraComponent.h>
#include <HorizonScene/Components/TransformComponent.h>
#include <HorizonScene/Components/EnvironmentComponent.h>
#include <HorizonScene/Components/ScriptComponent.h>
#include <HorizonScene/Components/HierarchyComponent.h>
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <Types/TypeRegistry.h>      // eager struct/enum registration (type index)
#include <Localization/Localization.h> // the string tables
#include <nlohmann/json.hpp>
#include <Types/UUID.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>                // the host services a Ctx carries (see g_host)
#include <unordered_set>
#include <SDL3/SDL.h>
#include <SDL3/SDL_tray.h>   // the tray icon (plan A7)
#include <list>              // tray ids: addresses SDL's userdata may keep
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <filesystem>

// File-local alias. It used to arrive transitively from the public
// HorizonRendering/ShaderManager.h, which declared it at global scope and so
// leaked `fs` into every consumer of that header.
namespace fs = std::filesystem;

namespace
{
// ── The render path the game's config asks for ───────────────────────────────
// The same config.json key the editor's Preferences combo writes ("RenderPath": 0 Forward,
// 1 Deferred), capability-gated: a backend that cannot do deferred stays forward. An absent key
// is the engine's default, Deferred (EditorConfig::RenderPath). One function because it is asked
// twice: at the end of OnInit, BEFORE the first material warm-up (which builds the G-buffer
// variants only on a deferred path and used to run a frame ahead of the per-frame push), and
// in that push.
static HE::RenderPath configuredRenderPath(IRenderer& r)
{
	const bool deferred = GlobalState::getInstance().getCustomConfigInt("RenderPath", 1) == 1
	                   && r.GetCapabilities().supportsDeferredRendering;
	return deferred ? HE::RenderPath::Deferred : HE::RenderPath::Forward;
}

// ── The frame of a borderless window (docs/he-apps-plan.md F3) ──────────────
// The grab band along the edges, in window POINTS, so it is the same physical
// thickness on a Retina screen as on a plain one. Six is what the desktops
// settle around; below four it is a band nobody can hit, above eight it starts
// eating the clicks of what is drawn at the edge of the window.
constexpr float kFrameBorderPoints = 6.0f;
// …and the smallest window an edge drag may leave behind. Handed to SDL as well
// as used by the manual resizer, so the platform that resizes for us and the
// platform we resize ourselves stop at the same place.
constexpr struct { int w, h; } kFrameMinPoints{ 320, 200 };

// ── The host half of every HE::impl::Ctx this file builds ─────────────────────
// Everything a Ctx carries that belongs to the APPLICATION rather than to the
// current scene: it is filled once in OnInit and outlives every world, physics
// world and script context. The scene-scoped handles (world, physics, content)
// stay per-call, because a scene switch replaces them.
//
// It exists so that exactly ONE place builds a Ctx here. Assembling one per call
// site is how the half-filled Ctx got everywhere: leave out `audio` and eleven
// audio rows silently return their neutral default, with nothing to see in the
// log. Fill this, and every row works from every call site by construction.
struct HostCtxParts
{
	AudioEngine*          audio    = nullptr;
	HorizonCode::Runtime* runtime  = nullptr;
	EntityHost*           entities = nullptr;
	// "Create/destroy an object of this class" as the host means it — the very
	// lambdas the HorizonCode services get, so a spawn from Lua, from Python and
	// from a Create Object node are the same operation and not three.
	std::function<uint32_t(const std::string&, const float*, const float*)> createObject;
	std::function<void(uint32_t)> destroyObject;
	std::function<void()>         quit;
	// The main window rows (Platform.Window.Window.setTitle/setSize/size on Window.main()) and Platform.App.requestRedraw. They
	// belong HERE and not at a call site, which is the lesson this struct exists
	// to teach: they were bound at the one Ctx the HorizonCode path builds, so a
	// Lua or Python script asking for the window size got a silent zero.
	std::function<void(const std::string&)> setWindowTitle;
	std::function<void(uint32_t, uint32_t)> setWindowSize;
	std::function<glm::vec2()>              windowSize;
	std::function<void()>                   requestRedraw;
	// The loading picture over the game: hold it longer, move its bar.
	std::function<void(bool)>               holdLoadingScreen;
	std::function<void(float)>              setLoadingProgress;
	// The other two title-bar buttons (plan F3), bound here for the reason the
	// three rows above are: a Lua script and a graph must reach the same window.
	std::function<void()>     minimizeWindow;
	std::function<void(bool)> setWindowMaximized;
	std::function<bool()>     windowMaximized;
	// The tray rows, bound for the same reason and in the same place.
	std::function<void(const std::string&)>                     showTray;
	std::function<void()>                                       hideTray;
	std::function<void(const std::string&, const std::string&)> addTrayItem;
	std::function<void()>                                       clearTrayMenu;
	std::function<bool(bool)>                                   setAutostart;
	std::function<bool()>                                       autostart;
	std::function<void(const std::string&, const std::string&)> addMenu;
	std::function<void(const std::string&, const std::string&, const std::string&,
	                   const std::string&)> addMenuItem;
	std::function<void(const std::string&)>                     addMenuSeparator;
	std::function<void()>                                       clearMenuBar;
	std::function<void(const std::string&, bool)>               setMenuItemEnabled;
	std::function<void(const std::string&, bool)>               setMenuItemChecked;
	std::function<bool(const std::string&)>                     menuItemEnabled;
	std::function<bool(const std::string&)>                     menuItemChecked;
	// The SECOND window (A5), bound here for the reason every row above is:
	// a Lua script, a Python script and a graph must all reach the same windows.
	std::function<uint32_t(const std::string&, uint32_t, uint32_t)> openWindow;
	std::function<void(uint32_t)>                                   closeWindow;
	std::function<void(uint32_t, const std::string&)>               setWindowTitleOf;
	std::function<void(uint32_t, uint32_t, uint32_t)>               setWindowSizeOf;
	std::function<glm::vec2(uint32_t)>                              windowSizeOf;
	// The anti-cheat host, bound here for the reason every row above is: a
	// graph's Respond To Report and a Lua onCheatDetected must reach the same
	// pending report, not two.
	HE::AntiCheat::AntiCheatHost* antiCheat = nullptr;
	// The multiplayer session, bound here for the reason every row above is: a
	// graph's Host Session and a Lua lobby script must open the SAME session,
	// not two. Non-null for the whole run and idle until somebody hosts or
	// joins — the net rows ask isActive(), never this pointer.
	NetGameSession* net = nullptr;
};
// One application per process; cleared in OnShutdown so nothing here outlives
// the object its lambdas capture.
HostCtxParts g_host;

// ── The tray (plan A7) ───────────────────────────────────────────────────────
// Beside g_host and for its reason: one application per process. SDL hands a
// tray entry's callback a bare void*, so the thing it points at must outlive the
// click and never move — a std::list of ids does both, a vector would not.
struct TrayItem { std::string id; };
SDL_Tray*            g_tray     = nullptr;
SDL_TrayMenu*        g_trayMenu = nullptr;
std::list<TrayItem>  g_trayIds;
// A click arrives from INSIDE SDL's event pump. Firing a graph from there would
// re-enter the interpreter in the middle of a frame, so the id waits here and
// the frame loop delivers it — the same shape the drop path uses.
std::vector<std::string> g_trayClicks;

// The menu bar changed and the SYSTEM bar has not been told yet (macOS). Set by
// the four app.*Menu* callbacks, acted on once per frame — a graph that builds a
// menu of six entries touches the bar seven times, and rebuilding NSMenus seven
// times to arrive at the same bar is six rebuilds nobody asked for.
bool g_menuDirty = false;

void SDLCALL trayEntryClicked(void* userdata, SDL_TrayEntry*)
{
    if (const TrayItem* item = static_cast<const TrayItem*>(userdata))
        g_trayClicks.push_back(item->id);
}

// ── Notifications (plan C) ───────────────────────────────────────────────────
// One function, three answers, and only one of them written where it can be
// seen working. macOS goes through UserNotifications (AppNotify.mm). Linux hands
// the text to `notify-send`, the tool every desktop that has a notification
// daemon ships with — the D-Bus call underneath it would be the same message
// with a protocol implementation around it, and this one is readable.
//
// Windows has neither and gets a warning instead of a wrong guess: its toasts
// need a WinRT activation identity and a Start-menu shortcut to post from, which
// is a piece of work rather than a fallback, and nothing here could be tested.
bool notifyAvailable()
{
#if defined(__APPLE__)
    return HE::AppNotify::available();
#elif defined(__linux__)
    return HE::Proc::which("notify-send").has_value();
#else
    return false;
#endif
}

bool notifyShow(const std::string& title, const std::string& body)
{
#if defined(__APPLE__)
    return HE::AppNotify::show(title, body);
#elif defined(__linux__)
    const auto tool = HE::Proc::which("notify-send");
    if (!tool)
    {
        HE_LOG_WARN(Core, "%s", "notify: notify-send is not installed — nothing was shown");
        return false;
    }
    // Title first, then the text, which is notify-send's own argument order.
    // Two arguments and never a shell line: a title with a quote in it would
    // otherwise be somebody else's command.
    HE::Proc::Options opt;
    opt.exe = *tool;
    opt.args.push_back(title.empty() ? body : title);
    if (!title.empty() && !body.empty()) opt.args.push_back(body);
    opt.timeoutMs = 5000;
    return HE::Proc::run(opt).ok();
#else
    (void)title; (void)body;
    HE_LOG_WARN(Core, "%s", "notify: not implemented on this platform yet");
    return false;
#endif
}

// What a login entry has to point at. SDL_GetBasePath gives the directory the
// executable lives in — inside a .app that is Contents/Resources, and launching
// THAT does nothing, so the bundle itself is what macOS is told to open.
std::filesystem::path executablePathForAutostart()
{
    // The executable carries the project's name since the export renames it.
    const std::filesystem::path exe = HE::Integrity::currentExecutablePath();
    if (exe.empty()) return {};
#ifdef __APPLE__
    const std::filesystem::path p = exe.parent_path();
    // …/Foo.app/Contents/Resources/ → …/Foo.app
    for (std::filesystem::path up = p; !up.empty() && up != up.root_path(); up = up.parent_path())
        if (up.extension() == ".app") return up;
#endif
    return exe;
}

void destroyTray()
{
    if (g_tray) SDL_DestroyTray(g_tray);   // takes the menu and its entries with it
    g_tray     = nullptr;
    g_trayMenu = nullptr;
    g_trayIds.clear();
}

void trayShow(const std::string& tooltip)
{
    if (g_tray)
    {
        // Already up: showing it again is how a tooltip is changed.
        SDL_SetTrayTooltip(g_tray, tooltip.empty() ? nullptr : tooltip.c_str());
        return;
    }
    // The icon the export generated — the same picture as the window's, because
    // an application with two different icons is two applications to whoever is
    // looking at the screen.
    SDL_Surface* icon = nullptr;
    std::vector<std::uint8_t> rgba;
    int w = 0, h = 0;
    if (const std::filesystem::path data = HE::GameLayout::dataDir(); !data.empty())
        if (HE::heLoadPngRGBA(data / "AppIcon.png", rgba, w, h))
            icon = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_RGBA32, rgba.data(), w * 4);

    g_tray = SDL_CreateTray(icon, tooltip.empty() ? nullptr : tooltip.c_str());
    if (icon) SDL_DestroySurface(icon);
    if (!g_tray)
    {
        HE_LOG_WARN(Core, "Platform.Tray.show: the system refused a tray icon (%s)", SDL_GetError());
        return;
    }
    g_trayMenu = SDL_CreateTrayMenu(g_tray);
}

void trayAddItem(const std::string& id, const std::string& label)
{
    if (!g_trayMenu)
    {
        HE_LOG_WARN(Core, "%s", "Platform.Tray.addItem: there is no tray yet — call Show Tray Icon first");
        return;
    }
    g_trayIds.push_back({ id });
    SDL_TrayEntry* entry =
        SDL_InsertTrayEntryAt(g_trayMenu, -1, label.c_str(), SDL_TRAYENTRY_BUTTON);
    if (!entry)
    {
        g_trayIds.pop_back();
        HE_LOG_WARN(Core, "Platform.Tray.addItem: %s", SDL_GetError());
        return;
    }
    SDL_SetTrayEntryCallback(entry, trayEntryClicked, &g_trayIds.back());
}

void trayClearMenu()
{
    if (!g_trayMenu) return;
    int count = 0;
    // Copied first: removing an entry invalidates the list SDL handed back.
    const SDL_TrayEntry** entries = SDL_GetTrayEntries(g_trayMenu, &count);
    std::vector<SDL_TrayEntry*> doomed;
    for (int i = 0; i < count; ++i)
        doomed.push_back(const_cast<SDL_TrayEntry*>(entries[i]));
    for (SDL_TrayEntry* e : doomed) SDL_RemoveTrayEntry(e);
    // The ids go with them; nothing points at them any more.
    g_trayIds.clear();
}

// The application's half of every Ctx. Also what Lua and Python get
// (ScriptContext::HostServices::bindCtx), so a script and a graph reach the same
// window, tray and menu without a second list of fields to forget one in.
void bindHostCtx(HE::impl::Ctx& c)
{
	c.audio         = g_host.audio;
	c.runtime       = g_host.runtime;
	c.entities      = g_host.entities;
	c.createObject  = g_host.createObject;
	c.destroyObject = g_host.destroyObject;
	c.requestQuit   = g_host.quit;
	c.setWindowTitle = g_host.setWindowTitle;
	c.setWindowSize  = g_host.setWindowSize;
	c.windowSize     = g_host.windowSize;
	c.requestRedraw  = g_host.requestRedraw;
	c.holdLoadingScreen  = g_host.holdLoadingScreen;
	c.setLoadingProgress = g_host.setLoadingProgress;
	c.minimizeWindow     = g_host.minimizeWindow;
	c.setWindowMaximized = g_host.setWindowMaximized;
	c.windowMaximized    = g_host.windowMaximized;
	c.showTray       = g_host.showTray;
	c.hideTray       = g_host.hideTray;
	c.addTrayItem    = g_host.addTrayItem;
	c.clearTrayMenu  = g_host.clearTrayMenu;
	c.setAutostart   = g_host.setAutostart;
	c.autostart      = g_host.autostart;
	c.addMenu          = g_host.addMenu;
	c.addMenuItem      = g_host.addMenuItem;
	c.addMenuSeparator = g_host.addMenuSeparator;
	c.clearMenuBar     = g_host.clearMenuBar;
	c.setMenuItemEnabled = g_host.setMenuItemEnabled;
	c.setMenuItemChecked = g_host.setMenuItemChecked;
	c.menuItemEnabled    = g_host.menuItemEnabled;
	c.menuItemChecked    = g_host.menuItemChecked;
	c.openWindow         = g_host.openWindow;
	c.closeWindow        = g_host.closeWindow;
	c.setWindowTitleOf   = g_host.setWindowTitleOf;
	c.setWindowSizeOf    = g_host.setWindowSizeOf;
	c.windowSizeOf       = g_host.windowSizeOf;
	c.antiCheat          = g_host.antiCheat;
	c.net                = g_host.net;
	// Not through g_host: notifications need nothing from the application object,
	// so they are the platform function itself and there is no state to capture.
	c.notify          = [](const std::string& t, const std::string& b) { return notifyShow(t, b); };
	c.notifyAvailable = [] { return notifyAvailable(); };
}

// The only Ctx factory in this file. `self` is the calling HorizonCode instance
// (0 for everything that is not a graph — the scene-request pump, Lua, Python).
HE::impl::Ctx apiCtx(HorizonWorld* world, PhysicsWorld* physics, ContentManager* content,
                    uint32_t self = 0)
{
	HE::impl::Ctx c;
	c.world   = world;
	c.physics = physics;
	c.content = content;
	c.self    = self;
	bindHostCtx(c);
	return c;
}

// What this runtime runs on before the config could name a backend, and what an
// unusable choice falls back to. It used to be a constexpr picked by __APPLE__,
// which stopped being the right question with the runtime flavours (A3b): an
// app-basic runtime links the software rasterizer ALONE, and defaulting it to
// Metal would throw in RendererFactory before the window opens. The library that
// links the backends is the only one that knows, so it answers.
static HE::RendererBackend defaultBackend()
{
	return RendererFactory::Default();
}

// Backends by NAME live in Application/GameBackendRules.h, next to the rules the
// EXPORT DIALOG writes config.json by — the two halves of the same question, and
// they disagreed once (see the header).

// Whether THIS runtime can create that backend at all. RendererFactory throws
// for one whose implementation was not compiled in, so the question has to be
// asked before the answer is used — a config authored for another platform, or
// for another runtime flavour, must fall back and not abort the game before its
// window opens. The duplicate #ifdef ladder that used to stand here is gone: it
// had to be kept in step with the factory by hand, and the flavours (A3b) are
// exactly the change that would have broken that.
bool backendAvailable(HE::RendererBackend backend)
{
	return RendererFactory::Available(backend);
}

bool windowModeFromName(const std::string& name, HE::WindowMode& out)
{
	if (name == "Windowed")   { out = HE::WindowMode::Windowed;   return true; }
	if (name == "Fullscreen") { out = HE::WindowMode::Fullscreen; return true; }
	if (name == "Borderless") { out = HE::WindowMode::Borderless; return true; }
	return false;
}

// The settings the export wrote next to the game data used to be read a SECOND
// time here and laid over whatever GlobalState had resolved. That overlay is
// gone, and with it the bug it could never have fixed: an overlay only covers
// the keys it carries, and the exporter deliberately leaves "GameBackend" out to
// mean "take the platform default" — so that one key kept showing through from
// the file underneath, which on a developer's machine is the EDITOR's. main()
// now pins GlobalState to this directory before the config is read at all
// (GlobalState::useShippedConfig), so there is only ever one file and no
// underneath to show through.
} // namespace


GameApplication::GameApplication(std::string startupPath)
	: HE::Application(std::move(startupPath))
{
	applyShippedConfig();
	// The audio device opens while SDL, the window and the renderer come up (see m_audioInit).
	// HE_AUDIO_NO_DEVICE (dev trees): mix without opening a device. The iOS simulator's
	// remote-IO unit times out and aborts the process on a Mac whose audio it cannot reach.
	bool audioNoDevice = false;
#if HE_FEATURE_ENV_OVERRIDES
	audioNoDevice = std::getenv("HE_AUDIO_NO_DEVICE") != nullptr;
#endif
	m_audioInit = std::async(std::launch::async, [this, audioNoDevice] { return m_audioEngine.init(audioNoDevice); });
	// So does the 256³ sky/cloud noise every backend bakes at renderer start (61 ms on the job
	// pool): the renderer takes the finished volume instead of baking it on the frame's path.
	// The software rasteriser has no sky; it would only hold 33 MB.
	if (m_backend != HE::RendererBackend::Software)
		HE::PrewarmSkyNoise3D(HE::SkyNoise3DResolution());
}
GameApplication::~GameApplication()
{
	// Waited for here, while its thread is alive: the probe's own destructor runs at the process's end, when Windows has
	// already ended every other thread, and a game quit in its first second or two stayed as a process without a window.
	// Not earlier: the renderer's shutdown has to tell the DLSS start to stop first.
	HE::Integrity::IntegrityProbe::instance().reset();
}

void GameApplication::applyShippedConfig()
{
	m_backend = defaultBackend();

	// The shipped config.json is already in: main() pinned GlobalState to this
	// directory before the base constructor read it, and every key below comes
	// from there and from nowhere else. The belt-and-braces line that used to
	// stand here — setConfigPersistent(false) — moved with it, because by the
	// time this function runs the base constructor has already had its chance to
	// CREATE a settings file in the player's home.
	HE_LOG_INFO(Core, "GameApplication: settings from %s",
	            GlobalState::configFilePath().string().c_str());

	// SDL_GetBasePath needs no SDL_Init, and inside a macOS .app it resolves to
	// Contents/Resources — the same directory OnInit reads project.hcfg and the
	// pak from, and where the exporter puts config.json. In the export layout
	// that is data/ beside the executable (GameLayout::dataDir).
	const fs::path dataDir = HE::GameLayout::dataDir();
	if (dataDir.empty())
		HE_LOG_WARN(Core, "%s",
			"GameApplication: SDL_GetBasePath returned null — the shipped project "
			"configuration cannot be located");

	// ── An application opens in a WINDOW ─────────────────────────────────────
	// The member's default is Fullscreen, which is right for a game and wrong
	// for a tool: nobody ships a todo list that takes over the display, and
	// docs/he-apps-plan.md says so ("eine App startet standardmäßig als
	// windowed, man kann sie ja dann maximieren").
	//
	// Which it is lives in project.hcfg, and that is read in OnInit — far too
	// late, the window exists by then. So it is peeked at here, into a LOCAL
	// config: this is only the default, and an explicit GameWindowMode below
	// still wins.
	//
	// The answer is LATCHED into m_appMode, because the window mode is not the
	// only thing that has to know before OnInit reads the real config: the
	// FPS-style mouse grab at the top of OnInit is the other one (plan E6).
	// OnInit overwrites the member from the same file a moment later, so this is
	// the same answer arriving earlier, not a second source of truth.
	if (!dataDir.empty())
	{
		ProjectConfig peek;
		if (HE::resolveProjectConfig(compiledGameBuildConfig(), dataDir, peek)
		        != HE::ProjectConfigSource::None
		    && peek.appMode)
		{
			m_appMode    = true;
			m_windowMode = HE::WindowMode::Windowed;
		}
		// The player's graphics-card choice (Thema 337) is a file of its own in the game's per-user folder: the
		// shipped config.json is read-only, and the choice has to be known before the renderer exists.
		{
			const std::string app = peek.projectName.empty() ? std::string("HorizonGame") : peek.projectName;
			std::string userDir;
			if (char* pref = SDL_GetPrefPath("HorizonCreations", app.c_str())) { userDir = pref; SDL_free(pref); }
#if HE_FEATURE_ENV_OVERRIDES
			// HE_SAVE_DIR (automated runs): every game of this name shares one prefs file and writes it whole, so a test
			// run beside the player's own game could put an old save back. APPDATA does not help, the shell names the real folder.
			if (const char* own = std::getenv("HE_SAVE_DIR"); own && *own) userDir = own;
#endif
			if (!userDir.empty())
			{
				HE::setGpuChoiceDirectory(userDir);
				// fs/save sandbox: the same per-user dir (never the install dir, which may be
				// read-only). All script/graph file I/O is jailed under <userDir>/Saved. Long before
				// fireInit and the player host's BeginPlay — "load the save on startup" is the most
				// common save pattern, and with an empty root every fs/save call silently no-ops.
				HE::impl::fs::setSandboxRoot((std::filesystem::path(userDir) / "Saved").string());
			}
			// The player's settings live in the prefs file under that root. Read here because the
			// window opens in the mode the player chose; the rest is APPLIED later
			// (installPlayerSettings), once the audio device and its buses exist.
			HE::impl::settings::load();
		}

		// Config/ProjectSettings.json, the project's own word on its title,
		// shadows and physics — read HERE and not in OnInit because the title
		// is the window's, and GetConfig() is asked for the window before OnInit
		// runs. A missing file is the default (every build made before it
		// existed); a damaged one is logged and ALSO the default, because a
		// game must start either way.
		// A game built with HEGameBuildConfig.h carries them compiled in and does
		// not look for the file.
		if (!HE::resolveProjectSettings(compiledGameBuildConfig(), dataDir, m_projectSettings))
		{
			HE_LOG_WARN(Core, "GameApplication: %s is unreadable — using default project settings",
			            HE::projectSettingsPath(dataDir).string().c_str());
			m_projectSettings = HE::ProjectSettings{};
		}
	}

	// An absent key keeps what the member already holds, which is what a game
	// shipped before any of this existed: 1280x720 fullscreen, VSync on, on the
	// platform's built-in backend. Existing exports therefore boot unchanged.
	GlobalState& gs = GlobalState::getInstance();
	const int w = gs.getCustomConfigInt("GameWindowWidth",  static_cast<int>(m_windowWidth));
	const int h = gs.getCustomConfigInt("GameWindowHeight", static_cast<int>(m_windowHeight));
	if (w > 0 && h > 0)
	{
		m_windowWidth  = static_cast<uint32_t>(w);
		m_windowHeight = static_cast<uint32_t>(h);
	}
	if (const std::string mode = gs.getCustomConfigString("GameWindowMode");
	    !mode.empty() && !windowModeFromName(mode, m_windowMode))
		HE_LOG_WARN(Core, "GameApplication: unknown window mode '%s' — keeping the default",
		            mode.c_str());
	{
		const HE::impl::settings::Values& chosen = HE::impl::settings::values();
		m_startWindowMode = chosen.windowMode.value_or(m_windowMode);
		if (m_startWindowMode == HE::WindowMode::Fullscreen) m_startResolution = chosen.resolution;
	}
	m_vsyncOn = gs.getCustomConfigBool("GameVSync", m_vsyncOn);
	// Alt-tabbing out of a single-player game and coming back to a corpse is a
	// complaint, not a feature, so this is on by default. It is still a switch
	// and not an automatism: a game with its own pause menu wants to open THAT
	// on focus loss, and a multiplayer client must not freeze at all. Read once
	// here rather than per event — the file does not change mid-session.
	m_pauseOnFocusLoss = gs.getCustomConfigBool("PauseOnFocusLoss", m_pauseOnFocusLoss);

	if (const std::string name = gs.getCustomConfigString("GameBackend"); !name.empty())
	{
		// m_appMode is already latched above, off the same project.hcfg peek, so
		// the software-renderer question can be asked here. The verdict itself is
		// shared with the export dialog (Application/GameBackendRules.h).
		HE::RendererBackend wanted = m_backend;
		switch (HE::BackendRules::verdictForShipped(name, m_appMode, wanted, backendAvailable))
		{
		case HE::BackendRules::Shipped::Use:
			m_backend = wanted;
			break;
		case HE::BackendRules::Shipped::UnknownName:
			HE_LOG_WARN(Core, "GameApplication: unknown graphics backend '%s' — using the default",
			            name.c_str());
			break;
		case HE::BackendRules::Shipped::NotBuilt:
			HE_LOG_WARN(Core, "GameApplication: graphics backend '%s' is not in this build — using the default",
			            name.c_str());
			break;
		case HE::BackendRules::Shipped::UiOnlyForGame:
			// A config.json carrying this name produced a window filled with the
			// one colour it clears to and no scene in it, with no error anywhere
			// to point at it.
			HE_LOG_WARN(Core, "%s",
			            "GameApplication: the software renderer draws user interface only — "
			            "a game would show an empty window; using the default instead");
			break;
		}
	}
}

HE::ApplicationConfig GameApplication::GetConfig() const
{
	HE::ApplicationConfig cfg;
	// The title the project gave itself (Project Settings ▸ Game), else the
	// project name, else the bare runtime's. Only the WINDOW takes the title:
	// the save directory (SDL_GetPrefPath in OnInit) stays on the project name,
	// or retitling a game would strand every player's saves.
	cfg.windowprops.title  = !m_projectSettings.game.title.empty() ? m_projectSettings.game.title
	                       : m_config.projectName.empty()          ? std::string("HorizonGame")
	                                                               : m_config.projectName;
	cfg.windowprops.width  = m_windowWidth;
	cfg.windowprops.height = m_windowHeight;
	cfg.windowprops.vsync  = m_vsyncOn;
	cfg.windowprops.mode   = m_startWindowMode;
	if (m_startResolution)
	{
		cfg.windowprops.fullscreenWidth       = m_startResolution->width;
		cfg.windowprops.fullscreenHeight      = m_startResolution->height;
		cfg.windowprops.fullscreenRefreshRate = m_startResolution->refreshRate;
	}
	cfg.backend            = m_backend;

	// ── Splash ───────────────────────────────────────────────────────────────
	// The project asked for one (Project Settings ▸ Game ▸ Splash) AND the
	// export put the picture beside project.hcfg. Both, deliberately: the
	// SplashScreen draws its built-in branding when it has no logo, and a
	// shipped game opening a window that says "Horizon Engine" is the engine
	// advertising itself inside somebody else's product. No picture, no splash.
	if (m_projectSettings.game.splashEnabled)
	{
		if (const fs::path data = HE::GameLayout::dataDir(); !data.empty())
		{
			const fs::path logo = data / "Splash.png";
			std::error_code ec;
			if (fs::is_regular_file(logo, ec))
			{
				cfg.splash.enabled  = true;
				cfg.splash.style    = m_projectSettings.game.splashStyle == "fullscreen"
				                    ? HE::SplashStyle::Fullscreen : HE::SplashStyle::Panel;
				cfg.splash.logoPath = logo.string();
				cfg.splash.title    = cfg.windowprops.title;
				cfg.splash.subtitle = m_projectSettings.game.splashSubtitle;
			}
			else
				HE_LOG_WARN(Core, "GameApplication: splash is on but %s is missing — no splash",
				            logo.string().c_str());
		}
	}
	return cfg;
}

std::unique_ptr<IRenderer> GameApplication::CreateRenderer()
{
	// The flavour goes in the log next to the backend because the two are the
	// whole difference between the three shipped runtimes, and a report that
	// says "the app is slow" is worth nothing without knowing which one ran.
	// The build profile likewise: "F9 does nothing" is a release build.
	HE_LOG_INFO(Core, "GameApplication: creating renderer (runtime flavour '%s', build profile '%s')",
	            RendererFactory::RuntimeFlavor(), HE::kBuildProfileName);
	return RendererFactory::Create(m_backend);
}

void GameApplication::OnInit()
{
	// Said once, in the log, whichever way: "the key does nothing" is most often "this
	// build does not have the key", and the build configuration in the startup banner
	// is the ENGINE's, not this executable's.
	// Two doors: this executable was built with them (Debug/RelWithDebInfo or
	// -DHE_GAME_DEV_HOTKEYS=ON), or the export profile asked for them (project.hcfg,
	// "Development hotkeys" in the export dialog) - the second is what lets an
	// exported Release runtime answer F10. A release-profile build (SDK export) has
	// neither door: the keys, the card and this log line are not compiled in.
#if HE_FEATURE_DEV_HOTKEYS && defined(HE_GAME_DEV_HOTKEYS)
	m_devHotkeys = true;
#endif
	HE_LOG_INFO(Core, "%s", "GameApplication::OnInit");

	// Rumble reaches the pads through Input, which the script API cannot see.
	// The gate opens right away — the packaged game is always "playing", and
	// a start-up script may want to rumble before the first frame. OnRender
	// feeds the pause edge; OnShutdown takes both down again.
	HE::impl::input::setRumbleSink({
		[this](float low, float high, uint32_t ms) { return input().rumble(low, high, ms); },
		[this](float l, float r, uint32_t ms)      { return input().rumbleTriggers(l, r, ms); },
		[this]()                                   { input().stopRumble(); } });
	HE::impl::input::setRumbleGate(true, false);

	// Grab the mouse on startup (FPS-style look). Done first so it holds even on
	// the early-return paths below (no hcfg / no pak); Esc toggles it back so the
	// cursor is always reachable. The window is already open by the time OnInit runs.
	//
	// …and that last sentence is exactly why an APPLICATION must not come
	// through here (plan E6). The window is open, so this hides the system
	// cursor and puts the window into relative mode; the release further down,
	// once project.hcfg is read, undoes it — but a tool that flashes the pointer
	// away on launch is a tool that looks like a game engine's leftovers. The
	// constructor already peeked at the same file, so the answer is available
	// before the grab rather than after it. A game, and every path where there
	// is no hcfg to peek at, behaves exactly as before.
	if (!m_appMode)
		setMouseCaptured(true);

	// Enable SDL text-input so focused in-game TextInput widgets receive
	// SDL_EVENT_TEXT_INPUT. Harmless when no field is focused (OnEvent only
	// routes text while a widget field has focus). Not where the keyboard is on
	// screen (iOS): there it would cover half the game from the first frame on;
	// a focused field has to ask for it instead (Hive #364, step 5).
	if (SDL_Window* w = window() ? window()->GetNativeWindow() : nullptr)
		if (!SDL_HasScreenKeyboardSupport())
			SDL_StartTextInput(w);

	// The shipped data: <exe dir>/data, or the base path itself (.app, old flat
	// exports). Named exeDir from the time both were the same folder.
	const std::filesystem::path exeDir = HE::GameLayout::dataDir();
	if (exeDir.empty())
	{
		HE_LOG_WARN(Core, "%s", "GameApplication: SDL_GetBasePath returned null");
		return;
	}

	// ── The window icon (plan A7) ────────────────────────────────────────────
	// AppIcon.png sits beside the data because the exporter generated it there.
	// On macOS the Dock icon comes from the bundle's .icns and setting one here
	// would replace it with the bare bitmap, so this is the other platforms'
	// path — where the window icon IS the taskbar entry. Same reasoning the
	// editor's own icon follows.
#ifndef __APPLE__
	if (SDL_Window* w = window() ? window()->GetNativeWindow() : nullptr)
		HE::heSetWindowIcon(w, exeDir / "AppIcon.png");
#endif

	// Compiled-in values (HEGameBuildConfig.h, an SDK export) win; the prebuilt
	// runtime has none and reads project.hcfg as it always did.
	m_configSource = HE::resolveProjectConfig(compiledGameBuildConfig(), exeDir, m_config);
	const bool haveConfig = m_configSource != HE::ProjectConfigSource::None;
#if HE_FEATURE_DEV_HOTKEYS
	if (haveConfig && m_config.devTools) m_devHotkeys = true;
	HE_LOG_INFO(Core, "%s", m_devHotkeys
		? "GameApplication: development hotkeys ON (V = VSync, F10 = stats card)"
		: "GameApplication: development hotkeys OFF - export with the Development profile's "
		  "\"Development hotkeys\" ticked, or build with Debug/RelWithDebInfo or -DHE_GAME_DEV_HOTKEYS=ON");
#endif
	if (!haveConfig)
	{
		HE_LOG_INFO(Core, "%s", "GameApplication: no project.hcfg — running without pak");
		return;
	}
	HE_LOG_INFO(Core, "GameApplication: project configuration %s",
	            HE::projectConfigSourceName(m_configSource));
	// Config/ProjectSettings.json beside it is already in m_projectSettings: the
	// constructor read it with the hcfg peek, because the window title in it is
	// needed before OnInit (applyShippedConfig).
	// The gamepad deadzones the project set (Project Settings > Input). Without
	// them the game keeps Input's own defaults, as every build has. Set before the
	// player's settings menu reads them back (impl::settings::Host below), so the
	// menu starts from what the game really uses.
	if (m_projectSettings.input.enabled)
	{
		input().stickDeadzone   = m_projectSettings.input.stickDeadzone;
		input().triggerDeadzone = m_projectSettings.input.triggerDeadzone;
	}
	// The graphics block the renderer is pushed from, every frame (the push below
	// reads m_projectSettings.graphics, not the config keys). It starts as what
	// those keys hold, which is what the game has always drawn — when the project
	// owns its graphics the export wrote its values into them — so nothing changes
	// until something changes the struct: HE::applyQualityPreset, a script's
	// quality row. clamp() also drops a preset tag the keys no longer match.
	HE::readGraphicsFromConfig(m_projectSettings.graphics, GlobalState::getInstance());
	m_projectSettings.clamp();
	// Application build (docs/he-apps-plan.md A1): everything below that belongs
	// to a GAME is skipped. Latched into a member because half a dozen places
	// downstream ask, and reaching into m_config at each of them invites one of
	// them being forgotten.
	m_appMode = m_config.appMode;
	m_widgets.setThemeSwitching(projectSupportsThemes(m_config));
	if (m_appMode)
	{
		HE_LOG_INFO(Core, "%s", "GameApplication: application mode — no world, no physics, "
		                        "no scene");
		// Normally already false: the grab at the top of OnInit is skipped for an
		// application, off the constructor's peek at this same file. This is the
		// case the peek cannot answer — a config that only becomes readable HERE
		// (SDL_GetBasePath disagreeing with itself, a hcfg written between the
		// two reads). Cheap, and an app that swallowed the cursor is not a bug
		// the user can talk their way out of.
		setMouseCaptured(false);
		// A2: draw on events, not on a clock.
		setEventDriven(true);

		// ── F3: the frame this window asked the OS to leave off ──────────────
		// Borderless plus an application means "I draw my own title bar", and
		// from that moment the OS has to be told what its picture means: which
		// part carries the window, which parts are its edges. The widget tree
		// answers both, through one callback, and the whole rest of the feature
		// is that answer being right.
		//
		// Only for an application, and only for Borderless: a game that goes
		// borderless means "fullscreen without the mode switch", and a fullscreen
		// window with draggable regions in it would be a window the user could
		// pull off their screen.
		if (m_windowMode == HE::WindowMode::Borderless && window())
		{
			// The same floor the manual resizer clamps to, given to SDL as well:
			// on Windows and Linux the window manager does the resizing and would
			// otherwise let the window shrink to nothing.
			if (SDL_Window* fw = window()->GetNativeWindow())
				SDL_SetWindowMinimumSize(fw, kFrameMinPoints.w, kFrameMinPoints.h);
			window()->SetHitTest([this](int px, int py) { return frameHitAt(px, py); });
			m_customFrame = true;
			HE_LOG_INFO(Core, "%s", "GameApplication: borderless window — the widget tree "
			                        "owns the title bar and the resize edges (plan F3)");
		}
	}

	// Override content root set by Application base (it uses argv[0] + "Content")
	contentManager().setContentRoot((exeDir / "Content").string());
	// Index loose content (UUID → path) so a WIP build without a pak (or with
	// assets missing from the pak) still resolves scene references from disk.
	// No-op in a fully packaged build where Content/ doesn't exist.
	contentManager().scanContentDirectory();

	const std::string pakPath = (exeDir / m_config.hpakFilename).string();
	// AES key for an encrypted pak; nullptr for an unencrypted one. Preferred
	// source is the key compiled in with HEGameBuildConfig.h, then the key block
	// the exporter patched into THIS executable (EmbeddedPakKey.h — no key file
	// next to the game); the key in project.hcfg is the legacy fallback for
	// exports made against a runtime without the block. Only the source is
	// logged, never the key.
	const uint8_t* pakKey = nullptr;
	const HE::PakKeySource keySource = HE::selectPakKey(
		m_configSource, m_config, g_hePakKeyBlock.hasKey ? g_hePakKeyBlock.key : nullptr, pakKey);
	if (pakKey)
		HE_LOG_INFO(Core, "GameApplication: pak key from %s", HE::pakKeySourceName(keySource));
	// Mount (not eager-load): open + index the archive. Assets are then streamed on
	// background workers, seeded from what the scene actually references (below), so
	// only the reference-graph closure loads — unused pak assets are never touched.
	// pollAsyncResults() in OnRender registers arrivals on the main thread; the
	// renderer skips not-yet-resident assets, so the scene pops in over the first
	// frames. Mounting also enables overlay paks (patch/DLC/mods) later.
	// Reconstruct the packed-scene UUID (if any) to read the scene entry directly.
	HE::UUID sceneUuid{};
	if (m_config.hasPackedScene)
	{
		std::memcpy(&sceneUuid.hi, m_config.startupSceneUuid,     8);
		std::memcpy(&sceneUuid.lo, m_config.startupSceneUuid + 8, 8);
	}

	// A shipped game holds each block-compressed texture once, in the GPU: the backend frees the
	// CPU copy after its upload and the pak gives it back if a second upload needs it. Set before
	// the mount so no texture streams in without the rule. HE_KEEP_CPU_PIXELS=1 turns it off for
	// an A/B memory comparison.
	contentManager().setReleaseCpuPixelsAfterUpload(std::getenv("HE_KEEP_CPU_PIXELS") == nullptr);

	// The loading bar's steps in here (Run() gives OnInit 0.28 to 0.55); the names
	// show on the panel form of the splash only.
	splashStatus("Opening the game data", 0.28f);
	if (contentManager().mountPak(pakPath, pakKey))
	{
		HE_LOG_INFO(Core, "%s",
			("GameApplication: mounted " + m_config.hpakFilename).c_str());

		// Mod overlays: every .hpak in Mods/ of the data folder (data/Mods), mounted on
		// top of the base pak in alphabetical order. Same UUID = replacement,
		// new UUID = addition — this also lets a mod override the packed startup
		// scene, which is why mods mount BEFORE the scene is read below.
		if (m_config.enableModSupport)
		{
			const size_t mods = contentManager().mountPakOverlays(exeDir / "Mods");
			if (mods > 0)
				HE_LOG_INFO(Core, "%s",
					("GameApplication: mounted " + std::to_string(mods) + " mod pak(s)").c_str());
		}
	}
	else
		HE_LOG_WARN(Core, "%s", ("GameApplication: pak not found: " + pakPath).c_str());

	// ── Integrity manifest (anti-cheat plan §3.5) ─────────────────────────────
	// A mounted pak is what makes this a packaged build: hash the executable,
	// the engine libraries and every pak's TOC once, on a worker, so a host can
	// compare a joining client's list against its own. The inputs are collected
	// here, on the main thread, because the mount list is main-thread state; the
	// job only hashes its private copy. On macOS the exe and the engine dylibs
	// sit in Contents/MacOS while SDL_GetBasePath (exeDir) is Contents/Resources
	// with GameLogic.dylib — both directories are scanned, flat exports list the
	// same directory twice and the probe hashes each name once. The signed bytes
	// are what gets hashed (codesign/Authenticode run at export), on both sides
	// alike. A build without a pak is a dev run: no manifest, check off.
	if (contentManager().mountedPakCount() > 0)
	{
		HE::Integrity::Inputs in;
		in.executable = HE::Integrity::currentExecutablePath();
		if (!in.executable.empty())
		{
			in.libraryDirs.push_back(in.executable.parent_path());
			in.libraryDirs.push_back(in.executable.parent_path() / HE::GameLayout::kEngineDirName);
		}
		in.libraryDirs.push_back(exeDir);
		for (const auto& pak : contentManager().mountedPakIds())
			in.paks.push_back({ std::filesystem::path(pak.path).filename().string(), pak.tocHash });
		HE_LOG_INFO(AntiCheat, "IntegrityProbe: hashing %s + libraries + %zu pak(s) in the background",
		            in.executable.filename().string().c_str(), in.paks.size());
		HE::Integrity::IntegrityProbe::instance().start(std::move(in));
	}
	else
		HE_LOG_INFO(AntiCheat, "%s", "integrity check off: no pak mounted (dev build)");

	// User-defined types (Struct/Enum assets): register their definitions in the
	// process-global TypeRegistry BEFORE anything scripts — the Lua/Python
	// bootstrap generates Engine.Scripting.HorizonCode.enums/Engine.Scripting.HorizonCode.structs from it, and graph type
	// pins resolve against it. Packed builds read the exporter's type index
	// (pak entries are UUID-keyed, on-demand streaming would never "happen to"
	// touch a definition); loose dev runs walk the content dir.
	{
		size_t types = 0;
		const auto idxBytes = contentManager().readMountedEntry(sceneUuidForPath(kTypeIndexEntry));
		if (!idxBytes.empty())
		{
			const auto idx = nlohmann::json::parse(idxBytes.begin(), idxBytes.end(),
			                                       nullptr, /*allow_exceptions=*/false);
			if (idx.is_array())
				for (const auto& e : idx)
					if (e.is_string() &&
					    !(contentManager().loadAsset(e.get<std::string>()) == HE::UUID{}))
						++types;
		}
		else
			types = HE::TypeRegistry::refreshFromContent(contentManager());
		if (types)
			HE_LOG_INFO(Core, "%s",
				("GameApplication: registered " + std::to_string(types) +
				 " user type definitions").c_str());
		// The texts, before the Game Instance's OnInit or a scene asks for one (HE::loc). A player's own choice is
		// already in (GetConfig loaded it), the project's default is not: installPlayerSettings comes after OnInit.
		if (!HE::impl::settings::values().language && !defaultLanguage().empty()) HE::loc::chooseLanguage({ defaultLanguage() });
		if (const size_t tables = HE::loc::refreshFromContent(contentManager()))
			HE_LOG_INFO(Core, "GameApplication: %zu string table(s), language \"%s\"", tables, HE::loc::language().c_str());
	}

	// Compiled HorizonCode classes: the export may have translated the project's
	// graphs to native C++ (HorizonCodeGen library in HorizonEngine/, beside the
	// engine library it was built against; in the flat layout beside the data).
	// The loader refuses a library of another engine version or build profile.
	// Loaded once for process lifetime; every host below (GameInstance, createObject,
	// widgets, level scripts) consults the table and falls back to the
	// interpreter on a miss. A misconfiguration (hcfg says compiled, library
	// missing/rejected) is loud, not a silent slowdown.
	{
#if TARGET_OS_IPHONE
		// iOS loads no libraries: the export links the generated classes into the app.
		if (dlsym(RTLD_MAIN_ONLY, "HE_HorizonCodeGenClasses"))
			HorizonCode::compiledClasses().load({}, HE_VERSION_STRING);
#else
		const std::filesystem::path engineDir = HE::GameLayout::engineDir();
		HorizonCode::compiledClasses().load(
			(engineDir.empty() ? exeDir : engineDir) / HorizonCode::compiledLibraryName(),
			HE_VERSION_STRING);
#endif
		if (m_config.horizonCodeCompiled && !HorizonCode::compiledClasses().loaded())
			HE_LOG_WARN(Core, "%s",
				"GameApplication: project.hcfg says HorizonCode is compiled, but the "
				"HorizonCodeGen library is missing or was rejected — running interpreted");
	}

	// Native C++ classes: the project's own library (GameLogic, which the export
	// builds from Source/), in the same folder for the same reason. HERE and not
	// further down: the GameInstance, the entity and player hosts and the level
	// script each ask the table once, and a class it does not know by then never
	// runs. Not there = a project without C++, no warning needed.
#if TARGET_OS_IPHONE
	// The same classes, linked into the app (HE_IOS_GAME_SOURCES) instead of loaded.
	if (dlsym(RTLD_MAIN_ONLY, "HE_NativeClasses"))
		logicLoader().load({});
#else
	{
#ifdef _WIN32
		constexpr const char* kLogicName = "GameLogic.dll";
#elif defined(__APPLE__)
		constexpr const char* kLogicName = "GameLogic.dylib";
#else
		constexpr const char* kLogicName = "GameLogic.so";
#endif
		// Beside the data: the flat layout, and a library somebody put there by hand.
		std::error_code ec;
		for (const std::filesystem::path& dir : { HE::GameLayout::engineDir(), exeDir })
			if (!dir.empty() && std::filesystem::exists(dir / kLogicName, ec))
			{
				logicLoader().load(dir / kLogicName, /*hotCopy=*/false);
				break;
			}
	}
#endif

	// ── The theme, before anything is on screen ─────────────────────────────
	// Both halves BEFORE the GameInstance runs: OnInit is where the first widget
	// is created, and a widget created against the default theme and re-themed a
	// frame later is a flash of the wrong colours.
	//
	// The desktop's own light/dark is asked for here and again on
	// SDL_EVENT_SYSTEM_THEME_CHANGED, so an application set to "System" follows
	// it while it runs. Unknown (a platform SDL cannot ask) keeps the dark
	// default rather than guessing light.
	{
		// m_widgets, NOT m_world->widgets(): the world is built further down and
		// does not exist yet here. It BORROWS this manager when it is
		// (setWidgetManager), so the two are the same object from then on — but
		// only one of them can be reached this early.
		WidgetManager& wm = m_widgets;
		const SDL_SystemTheme sys = SDL_GetSystemTheme();
		if (sys == SDL_SYSTEM_THEME_LIGHT)     wm.setSystemThemeMode(HE::UIThemeMode::Light);
		else if (sys == SDL_SYSTEM_THEME_DARK) wm.setSystemThemeMode(HE::UIThemeMode::Dark);
		wm.setThemePreference(HE::uiThemePreferenceFromName(m_config.themeMode));
		if (!m_config.theme.empty())
		{
			if (const HE::UUID id = contentManager().loadAsset(m_config.theme); id != HE::UUID{})
				if (const ThemeAsset* a = contentManager().getTheme(id))
				{
					HE::UITheme t;
					if (HE::uiThemeFromJson(a->json, t)) wm.setTheme(t);
					else HE_LOG_WARN(Core, "GameApplication: theme '%s' is unreadable — "
					                       "using the built-in default",
					                 m_config.theme.c_str());
				}
			if (wm.theme().name == HE::uiDefaultTheme().name && !m_config.theme.empty())
				HE_LOG_INFO(Core, "GameApplication: theme '%s'", m_config.theme.c_str());
		}
		HE_LOG_INFO(Core, "GameApplication: theme mode %s (asked for %s)",
		            HE::uiThemeModeName(wm.themeMode()),
		            HE::uiThemePreferenceName(wm.themePreference()));
	}

	// App-wide GameInstance: load its graph. Preferred source: packed into the
	// .hpak (ships with the same codec/encryption/bundle layout); fallback: a loose
	// GameInstance.hcode next to the exe (dev runs on loose content). Empty → an
	// empty but referenceable GameInstance.
	{
		std::string giJson;
		const auto giBytes = contentManager().readMountedEntry(sceneUuidForPath(kGameInstanceEntry));
		if (!giBytes.empty())
		{
			giJson.assign(giBytes.begin(), giBytes.end());
			HE_LOG_INFO(Core, "%s", "GameApplication: loaded packed GameInstance graph");
		}
		else if (std::ifstream gif(exeDir / "GameInstance.hcode"); gif)
		{
			giJson.assign(std::istreambuf_iterator<char>(gif), std::istreambuf_iterator<char>());
			HE_LOG_INFO(Core, "%s", "GameApplication: loaded loose GameInstance.hcode");
		}
		// Compiled GameInstance takes precedence; the graph still ships in the
		// pak, so a fallback (or an older runtime) interprets it unchanged.
		if (auto compiled = HorizonCode::compiledClasses().create(kGameInstanceEntry))
		{
			m_gameInstance.runtime().setGameInstanceCompiled(std::move(compiled));
			HE_LOG_INFO(Core, "%s", "GameApplication: GameInstance running compiled");
		}
		else
		{
			if (giJson.empty())
				HE_LOG_WARN(Core, "%s",
					"GameApplication: no GameInstance graph found — app lifecycle/UI scripts will not run");
			m_gameInstance.setGraph(giJson);
		}
	}

	// The fs/save sandbox and the player's saved settings are in place since the
	// constructor (applyShippedConfig).
	// What this build may reach outside itself, straight off the hcfg. Set even
	// when everything is false: perm::set replaces the whole struct, and a
	// process that ran an application with permissions and then one without has
	// to end up with the second one's answer.
	{
		HE::impl::perm::Grants g;
		g.files     = m_config.allowFiles;
		g.processes = m_config.allowProcesses;
		g.network   = m_config.allowNetwork;
		HE::impl::perm::set(g);
	}
	// Which scripts the text in this build is written in, straight off the hcfg
	// and before anything draws: the atlas is baked once, on first use, so this
	// is the only moment it can be decided. A shipped app never sees the editor,
	// which is why the answer travels in the config rather than being asked.
	HE::uiSetFontScripts(m_config.fontScripts);
	HE::uiSetFontWeightBold(m_config.fontWeightBold);

	// Savegames: the shipped game IS play mode, and save.create() resolves the
	// project's default template from the hcfg.
	HE::impl::save::setDefaultTemplate(m_config.defaultSaveTemplate);
	HE::impl::save::setPlayMode(true);

	// The GameInstance's UI is APP-LEVEL: widgets live in m_widgets (owned here,
	// not by any world), so they exist before the first world and PERSIST across
	// scene switches — the world only holds the 3D scene. Wire it onto the app
	// runtime, then wire the runtime services (widget/object/engine calls) so the
	// GameInstance's OnInit can create UI. Services target m_widgets + the app
	// runtime directly (not m_world), which is what lets OnInit fire FIRST — before
	// any world exists.
	m_widgets.setRuntime(&m_gameInstance.runtime());
	// Lua and Python hear the widgets' events too (UI.md); resolved at call
	// time, so a script context made later is the one that hears them.
	m_widgets.setScriptEventSink([this](int widget, uint32_t element, const char* event, const HorizonCode::Value& arg)
	{ WidgetScriptEvents::deliver(m_scriptContext.get(), m_scriptInstances, m_widgets.scriptOwner(widget),
	                              widget, element, event, arg); });
	m_widgets.setSoundSink([this](const std::string& path)
	{
		// An element's Hover / Click / Focus Sound: flat (no position), on the
		// asset's own bus. Silent while audio is not running.
		if (!m_audioEngine.isInitialized() || path.empty()) return;
		const AudioAsset* a = contentManager().getAudio(contentManager().localized(contentManager().loadAsset(path)));
		if (a && !a->audioData.empty()) m_audioEngine.play(*a);
	});
	// What an InputGlyph writes on its keycap: player one's binding on the device in hand.
	m_widgets.setInputGlyphSource([this](const std::string& action) { return m_playerHost.glyphName(action); });
	// The drawn menu bar's entries (Windows, Linux) reach the scripts too, like the macOS bar's below.
	m_widgets.setMenuItemSink([this](const std::string& id)
	{ PlatformEvents::menuItem(id, &m_gameInstance.runtime(), m_scriptContext.get(), &m_scriptInstances); });
	// Script and native subscriptions to HorizonCode variables (watchVariable)
	// are reported through this one hook at the frame-end
	// compare; HcWatchEvents routes them, the same code the editor's play mode
	// runs. Everything is looked up at call time: the script context is
	// replaced on every scene switch.
	m_gameInstance.runtime().onVariableChanged =
		[this](HorizonCode::InstanceId owner, const std::string& var, const HorizonCode::Value& old,
		       const HorizonCode::Value& now, const std::vector<uint64_t>& tokens)
		{
			HcWatchEvents::dispatch(m_gameInstance.runtime(), owner, var, old, now, tokens,
			                        m_scriptContext.get(), &m_scriptInstances);
		};
	{
		HorizonCode::Runtime::Services svc;
		svc.createWidget  = [this](const std::string& p, const HorizonCode::SpawnValues& spawn)
		{ return m_widgets.createWidget(contentManager(), p, &spawn); };
		svc.showWidget    = [this](int id){ m_widgets.showWidget(id); };
		svc.hideWidget    = [this](int id){ m_widgets.hideWidget(id); };
		svc.destroyWidget = [this](int id){ m_widgets.destroyWidget(id); };
		// The app-level half of every Ctx, published once, here: this is where the
		// object services are written, and a second copy of them somewhere else is
		// how the two paths drift apart.
		g_host.audio    = &m_audioEngine;
		g_host.runtime  = &m_gameInstance.runtime();
		g_host.entities = &m_entityHost;
		g_host.antiCheat = &m_antiCheat;
		g_host.net       = &m_netSession;
		// ONE anti-cheat host: the session attaches its service to the host the
		// rows above read and the frame below pumps, not to a second one of its own.
		m_netSession.setAntiCheatHost(&m_antiCheat);
		// The session's two callbacks into the application, bound once here for
		// the reason g_host exists at all: binding them per call site is how the
		// half-filled Ctx got everywhere.
		//
		// SPAWN. HE_Scene cannot make an object of a class — resolving the
		// engine base, sending only Entity classes through EntityHost and
		// registering a PlayerCharacter with the PlayerHost are all the host
		// application's job (SpawnReplicator.h). This is the naht step 4 left
		// open. `owner` decides the last of those three: a character that
		// belongs to somebody ELSE must not be handed to our PlayerHost, or
		// every local key press would drive two characters.
		m_netSession.setSpawnFunction(
			[this](const std::string& classPath, const glm::vec3& pos, const glm::vec3& rot,
			       HE::Net::Game::PlayerId owner) -> Entity {
				return spawnReplicatedObject(classPath, pos, rot, owner);
			});
		// DESPAWN goes through the same door Destroy Object does — the class's
		// Destruct runs, the body goes back to physics, the entity tree goes —
		// rather than deleting the entity behind its own logic's back.
		m_netSession.setDespawnFunction([this](Entity e) {
			if (const HorizonCode::InstanceId inst = m_entityHost.instanceOf(e))
				g_host.destroyObject(inst);
		});
		// POSSESS. The host says which entity is ours; the session has already
		// made prediction drive it, and this is the other half — the local
		// controller takes it, so the camera rig, the input forwarding and
		// player.character() all agree with the host (plan §5.4 point 3).
		m_netSession.setControlFunction([this](Entity character, std::uint32_t netId) {
			(void)netId;
			possessLocally(character);
		});
		// REPLICATED VARIABLES. The property replicator reads a HorizonCode
		// class's variables straight out of the interpreter, and EntityHost is
		// the only thing that knows which instance sits on which entity — the
		// same seam as the spawn function above, and bound in the same place.
		m_netSession.setVariableSource(
			&m_gameInstance.runtime(),
			[this](Entity e) { return m_entityHost.instanceOf(e); });
		// How a report reaches the scripts: the Game Instance, the level script,
		// the entity's class, the Lua/Python instances, the native module — one
		// dispatcher shared with the editor's play mode (AntiCheatEvents), so a
		// handler that works in the preview works in the shipped build.
		m_antiCheat.setEventSink([this](int reportId, const HE::AntiCheat::Report& r) {
			AntiCheatEvents::dispatch(reportId, r, &m_gameInstance.runtime(), m_world.get(),
			                          &m_entityHost, m_antiCheat.replication(),
			                          m_scriptContext.get(), &m_scriptInstances);
		});
		// Where the reports go (plan §3.7): the project's URL, empty by default
		// and then nothing leaves the machine. The shipped build has no
		// directory session id yet; the title names the project to a collector
		// that serves several games. The editor never configures this — its
		// preview strips Telemetry from every response.
		m_antiCheat.configureTelemetry(m_projectSettings.antiCheat.telemetryUrl, std::string(),
		                               m_projectSettings.game.title);
		// The shipped game IS the application, so Platform.App.quit leaves the loop for
		// real (the editor binds the same hook to stopping play mode instead).
		g_host.quit     = [this]{ Quit(); };
		// The shipped build owns its window outright, so unlike the editor there
		// is nothing to protect here — a graph that resizes it means it. And
		// "quit" means quit: the shipped game IS the application, so app.quit
		// leaves the loop for real (the editor binds the same hook to stopping
		// play mode instead). A main menu's Exit button has nothing else to call.
		g_host.setWindowTitle = [this](const std::string& t) { setWindowTitle(t); };
		g_host.setWindowSize  = [this](uint32_t w, uint32_t h) { setWindowSize(w, h); };
		g_host.windowSize     = [this] {
			const HE::Window* w = window();
			return w ? glm::vec2(static_cast<float>(w->GetWidth()),
			                     static_cast<float>(w->GetHeight()))
			         : glm::vec2(0.0f);
		};
		g_host.requestRedraw  = [this] { requestRedraw(); };
		g_host.holdLoadingScreen  = [this](bool on) { holdLoadingScreen(on); };
		g_host.setLoadingProgress = [this](float p) { setLoadingProgress(p); };
		// The two title-bar buttons that had nothing to call (plan F3). Bound
		// wherever setWindowSize is bound and for the same reason: the shipped
		// game owns its window, so a graph that minimises it means it.
		g_host.minimizeWindow     = [this] { setWindowMinimized(); };
		g_host.setWindowMaximized = [this](bool on) { setWindowMaximized(on); };
		g_host.windowMaximized    = [this] { return windowMaximized(); };
		g_host.showTray       = [](const std::string& tip) { trayShow(tip); };
		g_host.hideTray       = [] { destroyTray(); };
		g_host.addTrayItem    = [](const std::string& id, const std::string& label)
		                        { trayAddItem(id, label); };
		g_host.clearTrayMenu  = [] { trayClearMenu(); };
		// Autostart needs three things the host is the only one to know: who this
		// application is, what it is called, and where its executable actually
		// sits right now — a login entry pointing at where it USED to be is worse
		// than none.
		g_host.setAutostart   = [this](bool on) {
			return HE::heSetAutostart(m_config.bundleId, m_config.projectName,
			                          executablePathForAutostart(), on);
		};
		g_host.autostart      = [this] { return HE::heAutostart(m_config.bundleId); };
		// The menu bar lives in the widget manager, which is where it is drawn.
		// Built row by row here rather than handed over whole: a graph adds a
		// menu, then its entries, and each call has to land somewhere.
		//
		// Every one of them only marks the bar dirty for the SYSTEM menu (macOS);
		// rebuilding NSMenus once per call would rebuild them four times while a
		// graph's OnInit lays out one menu, and the frame loop is where that kind
		// of work belongs anyway.
		g_host.addMenu = [this](const std::string& id, const std::string& label) {
			std::vector<HE::AppMenu> menus = m_widgets.menuBar();
			for (const HE::AppMenu& m : menus)
				if (m.id == id) return;   // adding the same menu twice is one menu
			menus.push_back({ id, label, {} });
			m_widgets.setMenuBar(std::move(menus));
			g_menuDirty = true;
		};
		g_host.addMenuItem = [this](const std::string& menuId, const std::string& id,
		                            const std::string& label, const std::string& shortcut) {
			std::vector<HE::AppMenu> menus = m_widgets.menuBar();
			for (HE::AppMenu& m : menus)
				if (m.id == menuId)
				{
					m.items.push_back({ id, label, false, shortcut });
					m_widgets.setMenuBar(std::move(menus));
					g_menuDirty = true;
					return;
				}
			HE_LOG_WARN(Core, "Platform.Menu.addItem: no menu called '%s'", menuId.c_str());
		};
		g_host.addMenuSeparator = [this](const std::string& menuId) {
			std::vector<HE::AppMenu> menus = m_widgets.menuBar();
			for (HE::AppMenu& m : menus)
				if (m.id == menuId)
				{
					m.items.push_back({ "", "", true, "" });
					m_widgets.setMenuBar(std::move(menus));
					g_menuDirty = true;
					return;
				}
		};
		g_host.clearMenuBar = [this] { m_widgets.setMenuBar({}); g_menuDirty = true; };
		// The two rows that change while the program runs. Straight through to
		// the manager rather than round the copy-modify-setMenuBar dance the
		// four above do: setMenuBar closes an open menu, and this is the call a
		// graph makes precisely while one is open.
		g_host.setMenuItemEnabled = [this](const std::string& id, bool on) {
			if (!m_widgets.setMenuItemEnabled(id, on))
				HE_LOG_WARN(Core, "Platform.Menu.setItemEnabled: no menu entry called '%s'",
				            id.c_str());
			else g_menuDirty = true;
		};
		g_host.setMenuItemChecked = [this](const std::string& id, bool on) {
			if (!m_widgets.setMenuItemChecked(id, on))
				HE_LOG_WARN(Core, "Platform.Menu.setItemChecked: no menu entry called '%s'",
				            id.c_str());
			else g_menuDirty = true;
		};
		g_host.menuItemEnabled = [this](const std::string& id) {
			return m_widgets.menuItemEnabled(id);
		};
		g_host.menuItemChecked = [this](const std::string& id) {
			return m_widgets.menuItemChecked(id);
		};
		// ── A second window (A5, docs/he-apps-plan.md §13.3) ─────────────────
		// The shipped application owns its windows outright, so a graph that
		// opens one means it. createSecondaryWindow refuses on a renderer with
		// no path into a second window and says so there; 0 comes back here and
		// the graph reads it as "no window", which is the only honest answer.
		g_host.openWindow = [this](const std::string& title, uint32_t w, uint32_t h) -> uint32_t
		{
			HE::WindowProps p;
			p.title  = title.empty() ? "Window" : title;
			p.width  = w;
			p.height = h;
			// api is NOT set here on purpose: createSecondaryWindow forces the
			// main window's, because the SDL flags follow from it.
			return createSecondaryWindow(p).id;
		};
		g_host.closeWindow = [this](uint32_t id) { destroyWindow(HE::WindowHandle{ id }); };
		g_host.setWindowTitleOf = [this](uint32_t id, const std::string& t)
		{
			if (HE::Window* w = getWindow(HE::WindowHandle{ id })) w->SetTitle(t);
			else HE_LOG_WARN(Script, "Window.setTitle: no window with id %u", id);
		};
		g_host.setWindowSizeOf = [this](uint32_t id, uint32_t w, uint32_t h)
		{
			if (HE::Window* win = getWindow(HE::WindowHandle{ id })) win->SetSize(w, h);
			else HE_LOG_WARN(Script, "Window.setSize: no window with id %u", id);
		};
		g_host.windowSizeOf = [this](uint32_t id)
		{
			const HE::Window* win = getWindow(HE::WindowHandle{ id });
			return win ? glm::vec2(static_cast<float>(win->GetWidth()), static_cast<float>(win->GetHeight()))
			           : glm::vec2(0.0f);
		};
		g_host.createObject = [this](const std::string& p, const float* pos,
		                          const float* rot) -> uint32_t {
			// An Entity class has a BODY, so it goes through the host that gives
			// it one — before the compiled shortcut below, because it needs that
			// body whichever backend ends up serving its logic (EntityHost::bind
			// consults the compiled table itself). Creating it here instead would
			// produce a half-object: answers a Cast to Entity, owns no entity,
			// never ticks.
			if (m_entityHost.running())
				if (const HorizonCodeClassAsset* ea =
				        contentManager().getHorizonCodeClass(contentManager().loadAsset(p)))
				{
					// Copied NOW. resolveClassAsset below loads every ancestor of
					// this class, and asset pointers live in a dense vector — so
					// `ea` is dead from the next line, and the string it owns with
					// it. That matters twice here: it is the argument being passed
					// in, and it is read again afterwards.
					const std::string assetPath = ea->path;
					// The RESOLVED engine base: a class deriving from another class
					// that is an Entity is one too.
					const HorizonCode::ResolvedClass rc =
						HorizonCode::resolveClassAsset(contentManager(), assetPath);
					if (HorizonCode::engineClassIsA(rc.engineBase, "Entity"))
					{
						// ONLY THE AUTHORITY MAKES REPLICATED OBJECTS (plan §5.4
						// point 2). A client's own controller BeginPlay still
						// says Create Object, and without this it would stand a
						// second, purely local character next to the one the host
						// spawns and sends — two bodies, one player. Refused with
						// one line per class rather than silently, because a graph
						// author looking for their missing spawn deserves to find
						// the reason in the log.
						if (m_netSession.refuseClientSpawn(assetPath)) return 0u;
						// Placement travels with the spawn (null = authored), so
						// Construct/BeginPlay already run at the destination.
						const HorizonCode::InstanceId inst =
							m_entityHost.spawn(assetPath, entt::null, pos, rot).instance;
						// The PlayerHost no longer creates characters, so this is
						// the only place it can learn that one exists — and it has
						// to, or a project without a controller loses its input.
						if (HorizonCode::engineClassIsA(rc.engineBase, "PlayerCharacter"))
							m_playerHost.addCharacter(inst);
						return inst;
					}
				}
			// Below here the object has no body at all, so a placement has nothing
			// to be written to: pos/rot are deliberately dropped, not defaulted.
			//
			// Compiled class first (the whole per-asset hybrid is this lookup);
			// miss → the interpreted asset path, unchanged.
			if (auto compiled = HorizonCode::compiledClasses().create(p))
			{
				const HorizonCode::InstanceId inst =
					m_gameInstance.runtime().addCompiled(std::move(compiled));
				m_gameInstance.runtime().fireConstruct(inst);
				return inst;
			}
			const HE::UUID id = contentManager().loadAsset(p);
			const HorizonCodeClassAsset* a = contentManager().getHorizonCodeClass(id);
			if (!a) return 0u;
			// Same reason as the Entity branch above: the resolve loads, and the
			// asset pool moves when it does.
			const std::string assetPath = a->path;
			// The asset's OWN path is the class key, matching what the compiled
			// branch above gets from classKey() — so one class stays one class
			// to a Cast no matter which backend served this instance. The graph
			// is the FLATTENED one: this class plus what it inherits.
			HorizonCode::ResolvedClass rc =
				HorizonCode::resolveClassAsset(contentManager(), assetPath);
			const HorizonCode::InstanceId inst = m_gameInstance.runtime().addLevels(
				std::move(rc.levels), {}, { assetPath, rc.engineBase, rc.chain });
			m_gameInstance.runtime().fireConstruct(inst);
			return inst;
		};
		g_host.destroyObject = [this](uint32_t ref){
			auto& rt = m_gameInstance.runtime();
			if (ref == 0 || ref == rt.gameInstance()) return;
			// An Entity class owns a body; destroying the object takes it too, or
			// a mesh without logic stays standing in the scene. Read the entity
			// BEFORE the instance goes and destroy it AFTER, so Destruct can
			// still reach its own entity.
			const uint32_t owned = rt.ownedEntity(ref);
			rt.destroy(ref); // fires "Destruct"
			if (owned != 0 && m_world &&
			    m_world->registry().valid(static_cast<Entity>(owned)))
			{
				// Hand the bodies back BEFORE the entities go: afterwards the
				// hierarchy is gone and the subtree cannot be walked. After
				// Destruct rather than before, so a dying object's last frame of
				// logic still sees the physics it lived in.
				if (m_physicsWorld)
					m_physicsWorld->removeEntityTree(*m_world, owned);
				m_world->destroyEntity(static_cast<Entity>(owned));
			}
		};
		// HorizonCode reaches the two through its services; the registry rows that
		// Lua and Python call reach the SAME lambdas through the Ctx apiCtx()
		// builds. Copies of one std::function, not a second implementation.
		svc.createObject  = g_host.createObject;
		svc.destroyObject = g_host.destroyObject;
		// EngineCall nodes dispatch through the HE::impl registry against the CURRENT
		// world, physics and content — all resolved at CALL time, which is what
		// lets this be bound before OnInit has built any of them, and what makes a
		// scene switch (which replaces both the world and the physics world)
		// transparent to every graph. Both are still null while the GameInstance's
		// OnInit runs, and the null-Ctx tolerance covers that.
		svc.callApi = [this](HorizonCode::InstanceId self, const std::string& id,
		                     const std::vector<HorizonCode::Value>& args)
			-> std::vector<HorizonCode::Value> {
			const HE::impl::ApiFn* fn = HE::impl::find(id);
			// Unknown id — an old graph naming a row that was removed or renamed.
			// See the editor's twin for why this is said here and not in find().
			if (!fn) {
				{
					const std::string hint = HE::impl::replacementHint(id);
					HE_LOG_WARN(Script, "callApi: unknown engine api '%s' (%s) - call skipped", id.c_str(),
					            hint.empty() ? "removed or renamed?" : hint.c_str());
				}
				return {};
			}
			// The caller travels along — see the editor's twin — and so does the
			// whole app-level half of the Ctx (audio, runtime, entity host, the
			// object services, the window rows, quit): apiCtx() is the one place
			// that fills it.
			HE::impl::Ctx c = apiCtx(m_world.get(), m_physicsWorld.get(),
			                        &contentManager(), self);
			return fn->invoke(c, args);
		};
		// Compiled HorizonCode calling HE::impl directly gets the Ctx the
		// dispatcher above would have built, from the same builder and resolved
		// at the same moment (when its Engine::Scripting::HorizonCode::Scope opens).
		svc.apiCtx = [this](HorizonCode::InstanceId self, HE::impl::Ctx& out) {
			out = apiCtx(m_world.get(), m_physicsWorld.get(), &contentManager(), self);
		};
		m_gameInstance.runtime().setServices(std::move(svc));
	}

	// The (still empty) world the startup scene is loaded into below. The base
	// Application renders m_world each frame; OnRender ticks its gameplay systems.
	// The world borrows the app-level WidgetManager (setWidgetManager) so the
	// renderer + input see the GameInstance's UI, and a scene switch never clears it.
	// Built BEFORE fireInit: every widget.* engine call reaches the widgets through
	// Ctx::world, so a Play Animation in the Construct of a widget OnInit creates
	// found no world, returned false and the animation never started.
	m_world = std::make_unique<HorizonWorld>();
	m_camSweep = {};
	// Widgets + the level script join the app-wide runtime (shared with the
	// GameInstance), so any scene script can Get Game Instance / bind its events.
	m_world->setScriptRuntime(&m_gameInstance.runtime());
	m_world->setWidgetManager(&m_widgets);   // borrow the app-level UI

	// What a session needs, before the first script runs: one that hosts in its
	// onBeginPlay replicates this world and goes by the project's Multiplayer page
	// (plan §8.4: port, seats, relay), read out of the same
	// Config/ProjectSettings.json as the window title and the physics rate.
	m_netSession.setWorld(m_world.get());
	m_netSession.setProjectDefaults(m_projectSettings.multiplayer);
	m_netSession.setProjectAntiCheat(m_projectSettings.antiCheat);   // the Anti-Cheat page's switch

	// GameInstance OnInit fires before any scene. Its UI (m_widgets) and objects
	// are app-level, so they're up from frame one and survive scene loads.
	splashStatus("Loading the scene", 0.29f);
	m_gameInstance.fireInit();

	SceneSerializer serializer;
	bool sceneLoaded = false;
	// An application has no scene to load. The world above still exists and is
	// still handed to the renderer below, because it is what routes the widget
	// API (ScriptApi::createWidget goes through HorizonWorld::widgets) — it just
	// stays empty.
	if (!m_appMode && m_config.hasPackedScene)
	{
		// Preferred: binary (CBOR) scene packed into the .hpak.
		const auto sceneBytes = contentManager().readMountedEntry(sceneUuid);
		if (!sceneBytes.empty() && serializer.loadFromMemory(*m_world, sceneBytes))
		{
			sceneLoaded = true;
			// Key the level script by the packed scene's UUID so a compiled one
			// (if the export shipped it) is picked up at fireLevelLoaded.
			m_world->setLevelScriptKey(levelScriptKeyForUuid(sceneUuid));
			HE_LOG_INFO(Core, "%s", "GameApplication: loaded packed startup scene");
		}
		else
			HE_LOG_WARN(Core, "%s", "GameApplication: failed to load packed startup scene");
	}
	if (!m_appMode && !sceneLoaded && !m_config.mainSceneName.empty())
	{
		// Fallback: loose .hescene (JSON) next to the executable.
		const std::filesystem::path scenePath = exeDir / m_config.mainSceneName;
		if (serializer.load(*m_world, scenePath, SerializeFormat::JSON))
			HE_LOG_INFO(Core, "%s", ("GameApplication: loaded scene " + m_config.mainSceneName).c_str());
		else
			HE_LOG_WARN(Core, "%s", ("GameApplication: failed to load scene " + scenePath.string()).c_str());
	}
	setWorld(m_world.get());

	// What the scene names is read on the workers from here on, beside the physics world and
	// the scripts below. Nothing to stream without a scene: an app's assets are reached
	// through its widgets, which load on demand.
	if (!m_appMode)
	{
		m_sceneStreamToken = HE::CancelToken::create();
		HE_LOG_INFO(Core, "%s",
			("GameApplication: streaming " + std::to_string(streamSceneAssets(*m_world, m_sceneStreamToken)) +
			 " scene-referenced asset roots").c_str());
	}
	splashStatus("Preparing the world", 0.31f);

	// Player controller classes + input events: discover the project's input
	// assets, spawn the controllers on the shared runtime (Construct + BeginPlay)
	// and start pumping Tick/Input.* events (OnRender). After the scene load so
	// BeginPlay can reach scene entities through the engine-call API.
	// None of this exists in an application: no bodies to simulate, no player to
	// possess, no characters to animate. Left unstarted rather than started and
	// then fed an empty world, so the cost is zero rather than nearly zero — and
	// so their per-frame ticks below no-op on their own.
	if (!m_appMode)
	{
		// Physics first of the three, because startPhysics() is what hands the
		// entity host the world it builds spawned bodies in.
		startPhysics();
		// Then the entity host, still before the player host: a controller's
		// BeginPlay is where the game spawns its character with Create Object,
		// and that spawn is only served — with an entity, and now with a body on
		// it — while the entity host is running. The body half of that sentence
		// used to be a claim rather than a fact; EntityHost::spawn makes it true.
		if (m_world)
			m_entityHost.begin(m_gameInstance.runtime(), *m_world, contentManager());
		// The entity host is handed over so the player host can find the characters
		// the LEVEL already placed; it never spawns through it.
		m_playerHost.setLocalPlayerCount(m_projectSettings.game.localPlayers);
		m_playerHost.begin(m_gameInstance.runtime(), contentManager(), &m_entityHost);
		// The Lua/Python instances hear the same action events. The map is
		// still empty here (startScripts runs after the hosts) and is read per
		// tick, so a script that starts later is simply there the next frame.
		m_playerHost.setTextScripts(m_scriptContext.get(), &m_scriptInstances);
		// Last of the hosts: a player character spawned just above may be the very
		// entity whose state machine needs a sync graph.
		m_animatorHost.begin(m_gameInstance.runtime(), *m_world, contentManager());
	}

	// AFTER the player spawns, not before: a PlayerCharacter class brings its own
	// camera along, and that camera only exists once the class has been
	// instantiated. Checking first would find an empty scene, add a fallback
	// camera flagged isMain, and that fallback — created earlier — is the one the
	// extractor picks. The player would then own a camera nothing renders through.
	// Kept in application mode too, deliberately: the extractor and every backend
	// build their frame around an active camera, and a UI-only frame still goes
	// through that path. It costs one entity and nothing per frame — what an app
	// skips is the CONTROLLER (updateCameraController below), so the camera sits
	// still and WASD belongs to the UI.
	if (ensureDefaultCamera(*m_world))
		HE_LOG_INFO(Core, "%s",
			m_appMode ? "GameApplication: added the still camera the UI frame renders through"
			          : "GameApplication: added a default free-fly camera (scene had none)");

	// Audio: init the engine and start playOnStart sources, mirroring the editor's
	// play mode — packaged games get sound too (HC/script audio.* routes here).
	// The constructor started the device open; this only collects it (init() again if it was
	// never started, e.g. a subclass that skipped the constructor path).
	const bool audioOk = m_audioInit.valid() ? m_audioInit.get() : m_audioEngine.init();
	if (audioOk)
	{
		// The project's buses BEFORE the first source starts: a source names
		// its bus at play time, and one that does not exist yet means master.
		m_audioEngine.applyBusConfig(m_config.audioBuses);
		AudioSystem::playOnStart(*m_world, m_audioEngine, &contentManager());
	}
	else
		HE_LOG_WARN(Core, "%s",
			"GameApplication: audio device init failed — running silent");

	// The player's settings over all of that: after the buses (a saved volume
	// lands on the project's mixer, not under it) and after the window exists.
	installPlayerSettings();
	// The script API's streaming group (cellAt, isSettled, pin) asks the game's cell
	// runtime, for the whole life of the application — before the first script runs,
	// so a pin set in BeginPlay lands.
	HE::impl::streaming::install(&m_cellRuntime);

	// The renderer is up: a prewarmed sky noise it did not take (a backend with no sky) is dead
	// weight from here on.
	HE::DiscardSkyNoise3DPrewarm();

	// The material warm-up of the first frame builds the G-buffer variants only when the renderer
	// is already on the deferred path; the per-frame push that sets it comes later in that frame.
	// Say it now (a world game only: an app is forward and says so itself).
	if (!m_appMode)
		if (IRenderer* const rr = renderer())
			rr->SetRenderPath(configuredRenderPath(*rr));

	// Engine.UI.Cursor.setVisible: scripts release/re-grab the mouse.
	ScriptApi::setCursorHook([this](bool show){ setMouseCaptured(!show); });

	// ECS gameplay scripts (Lua/Python): the packaged game drives them exactly like
	// the editor's play mode, so a shipped game behaves like PIE.
	splashStatus("Starting the scripts", 0.35f);
	startScripts();

	// Level script "OnLevelLoaded" fires once the world + scripts are up; the
	// matching "OnLevelUnloaded" fires at shutdown.
	if (m_world) m_world->fireLevelLoaded();

	// LAST in OnInit: --host / --join open a session, and a session's registry
	// walk registers the scene's replicated entities — which needs the scene to
	// exist and its classes to be running. Everything above is that scene.
	applyNetLaunchArguments();

	if (!m_appMode)
	{
		// Once more, for what the hosts spawned and the scripts just put on (a player
		// character's meshes, a material); everything already asked for is skipped.
		streamSceneAssets(*m_world, m_sceneStreamToken);
		splashStatus("Loading the level", 0.37f, 0.55f);
		// The same patience the splash has with a level that never stops streaming
		// (SplashLife::kPatienceSeconds; a library loaded on demand exports no data to read).
		if (loadingScreenUp()) awaitStreaming(10.0);
	}
}

// The first frame draws what is there and reads the rest of what it needs from the package
// itself, one asset after the other, although the workers are reading the same ones: that was
// a third of the first frame. So behind a splash, wait here for the workers; each step moves
// the bar. Without a splash the level fills in over the first frames, as ever.
void GameApplication::awaitStreaming(double patience)
{
	using Clock = std::chrono::steady_clock;
	const auto until = Clock::now() + std::chrono::duration<double>(patience);
	size_t most = 1;
	while (isRunning() && Clock::now() < until)
	{
		const std::vector<HE::UUID> arrived = contentManager().pollAsyncResults(16);
		if (!arrived.empty() && renderer()) renderer()->WarmupMaterials(arrived);
		const size_t left = contentManager().asyncInFlightCount();
		if (left == 0) break;
		most = std::max(most, left);
		// Never 0: that is "one more piece done", and the bar would run to the end of the step
		// while a slow disk has not delivered anything.
		HE::startupPulse(std::max(1e-6f, 1.0f - static_cast<float>(left) / static_cast<float>(most)));
		SDL_PumpEvents();   // a bar that stands still does not do it, and Windows calls a silent window hung after 5 s
		if (arrived.empty()) SDL_Delay(1);
	}
}

// ── Shared scene bring-up steps ──────────────────────────────────────────────

bool GameApplication::ensureDefaultCamera(HorizonWorld& world)
{
	auto& reg = world.registry();
	for (auto e : reg.view<CameraComponent>()) { (void)e; return false; } // authored camera wins
	auto camE = world.createEntity("GameCamera");
	TransformComponent tc;
	tc.position = glm::vec3(0.0f, 2.0f, 8.0f); // back + up, looking toward -Z
	reg.emplace<TransformComponent>(camE, tc);
	CameraComponent cc; cc.isMain = true;
	reg.emplace<CameraComponent>(camE, cc);
	return true;
}

size_t GameApplication::streamSceneAssets(HorizonWorld& world, const HE::CancelToken& token,
                                          const std::vector<uint32_t>* onlyEntities)
{
	const auto refs = onlyEntities ? SceneSystems::collectAssetRefs(world, *onlyEntities)
	                               : SceneSystems::collectAssetRefs(world);
	HE::AsyncLoadOptions options;   // Low: never ahead of the frame's own work
	options.cancel = token;
	for (HE::UUID r : refs) contentManager().loadAssetAsync(r, {}, options);
	return refs.size();
}

void GameApplication::cancelZoneStreaming()
{
	for (auto& [zone, token] : m_zoneStreamTokens) token.cancel();
	m_zoneStreamTokens.clear();
}

std::function<bool(std::vector<uint8_t>&)> GameApplication::openCellFile(const std::string& path)
{
	// A cell file: the scene's entry in a mounted pak (shipped builds), else the
	// loose file in the project or next to the executable — the order
	// loadSceneInto looks in. The worker gets everything by value.
	if (auto pak = contentManager().detachedMountedEntryReader(sceneUuidForPath(path)))
		return [pak = std::move(pak)](std::vector<uint8_t>& out) { out = pak(); return !out.empty(); };
	std::vector<std::filesystem::path> candidates;
	if (!contentManager().contentRoot().empty())
		candidates.push_back(std::filesystem::path(contentManager().contentRoot()).parent_path() / path);
	if (const auto data = HE::GameLayout::dataDir(); !data.empty()) candidates.push_back(data / path);
	std::error_code ec;
	for (const auto& file : candidates)
		if (std::filesystem::exists(file, ec))
			return [file](std::vector<uint8_t>& out)
			{
				std::ifstream in(file, std::ios::binary);
				out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
				return !out.empty();
			};
	return {};
}

void GameApplication::streamCellAssets(HorizonWorld& world, const HE::CancelToken& token,
                                       const std::vector<uint32_t>& entities)
{
	// What a zone gets when it streams in (executeSceneRequests).
	streamSceneAssets(world, token, &entities);
}

void GameApplication::cellApiCtx(HE::impl::Ctx& ctx)
{
	ctx = apiCtx(m_world.get(), m_physicsWorld.get(), &contentManager());
}

HE::CellScriptHosts GameApplication::cellScriptHosts()
{
	HE::CellScriptHosts h;
	h.entities      = &m_entityHost;
	h.text          = m_scriptContext.get();
	h.textInstances = &m_scriptInstances;
	h.runtime       = &m_gameInstance.runtime();
	h.content       = &contentManager();
	return h;
}

void GameApplication::cellLoaded(HorizonWorld& world, entt::entity, const std::vector<entt::entity>& created)
{
	// Once the whole cell is built, like a zone's startScriptsFor: a BeginPlay sees
	// every entity of its cell and stands on its bodies.
	HE::startCellScripts(cellScriptHosts(), world, created);
}

void GameApplication::cellUnloading(HorizonWorld& world, entt::entity root)
{
	HE::stopCellScripts(cellScriptHosts(), world, root);
}

void GameApplication::updateLandscape(float dt)
{
	HE_PROFILE_SCOPE_N("Landscape");
	// Every call, not just the first: a scene swap replaces m_world (RenderExtractor reads this to
	// build the GI shadow kernel's height clipmap, step 4).
	if (m_world) m_world->setLandscapeRuntime(&m_landscape);
	if (!m_landscapeBound && renderer())
	{
		// Reads m_world at each call: a scene swap replaces the world, and the runtime keeps its own state.
		renderer()->SetLandscapeProvider([this](const glm::dmat4& vp, bool zeroToOne, HE::LandscapeRenderFrame& out) {
			if (m_world) m_landscape.buildRenderFrame(vp, m_world->origin(), zeroToOne, out);
		});
		m_landscape.setReliefLod(renderer()->GetCapabilities().landscapeSkirts);   // flat ground coarse, where the skirts are drawn
		// A backend that can swap the far data alone lets a render window move without emptying the tile atlas.
		m_landscape.setWindowKeepsAtlas(renderer()->GetCapabilities().landscapeCoarseRevision);
		m_landscapeBound = true;
	}
	// Ground for the physics world and a navmesh for the agents, both around the camera and the things that move. The physics world is
	// rebuilt with every scene, so it is attached when it changes; the runtime builds nothing for a scene without a landscape.
	if (m_landscapePhysics != m_physicsWorld.get())
	{
		m_landscape.setPhysics(m_physicsWorld.get());
		m_landscapePhysics = m_physicsWorld.get();
	}
	if (!m_landscapeNavigation)
	{
		const HE::LandscapeNavConfig nav;
		m_landscape.setNavigation(&nav);
		m_landscapeNavigation = true;
	}
	if (contentManager().contentRoot() != m_landscapeContentRoot)
	{
		m_landscapeContentRoot = contentManager().contentRoot();
		m_landscape.setProjectRoot(m_landscapeContentRoot.empty() ? std::filesystem::path{}
		                                                          : std::filesystem::path(m_landscapeContentRoot).parent_path());
	}
	m_landscape.update(*m_world, dt);
	// The entity cells follow the landscape's residency: their region gate takes the tile size and the store's radii, and is off again for a
	// scene without a tile landscape (the streamer keeps its config across scenes).
	{
		HE::CellRegionConfig want;
		if (m_landscape.active() && m_cellRuntime.active())
			want = HE::cellRegionConfigForLandscape(m_cellRuntime.streamer().manifest(), m_landscape.quadtree().tileM,
			                                        m_landscape.config().store.loadRadius, m_landscape.config().store.keepFactor);
		if (!HE::sameRegionConfig(want, m_cellRuntime.streamer().regionConfig())) m_cellRuntime.streamer().setRegionConfig(want);
	}
	m_landscapeStamps.sync(*m_world, m_landscape, contentManager());   // a project run without an export: its stamps are not baked yet
	m_landscapeProxies.sync(*m_world, m_landscape, contentManager(), renderer());
	// Entity cells that are not built yet (or any more) stand in as their baked proxy while the pack has one; the cell streamer ran
	// the frame before, so this reads what it holds.
	if (const HE::LandscapeHlodTable* hlod = m_landscape.active() ? m_landscape.hlod() : nullptr)
		m_hlodProxies.sync(*m_world, *hlod, m_cellRuntime.streamer(), m_landscape.cameraAbsolute(), contentManager(), renderer());
	else
		m_hlodProxies.clear(*m_world, contentManager(), renderer());
}

void GameApplication::updateCellStreaming(float dt)
{
	HE_PROFILE_SCOPE_N("CellStreaming");
	m_cellRuntime.update(*m_world, dt);
}

// ── Scene transitions ────────────────────────────────────────────────────────

bool GameApplication::loadSceneInto(HorizonWorld& world, const std::string& scenePath,
                                    bool additive, std::vector<entt::entity>* outCreated)
{
	SceneSerializer ser;
	// 1) Packed pak entry under the path-derived UUID (shipped builds).
	const HE::UUID pathUuid = sceneUuidForPath(scenePath);
	const auto bytes = contentManager().readMountedEntry(pathUuid);
	if (!bytes.empty())
	{
		const bool ok = additive ? ser.loadAdditiveFromMemory(world, bytes, outCreated)
		                         : ser.loadFromMemory(world, bytes);
		// A full load owns the world's level script — key it so fireLevelLoaded
		// can pick this scene's COMPILED level script when the export shipped one.
		if (ok && !additive) world.setLevelScriptKey(levelScriptKeyForUuid(pathUuid));
		return ok;
	}
	// 2) Loose JSON in the project (dev / WIP builds running on loose content),
	//    then 3) next to the executable. Scene paths are project-relative.
	std::filesystem::path candidates[2];
	int n = 0;
	if (!contentManager().contentRoot().empty())
		candidates[n++] = std::filesystem::path(contentManager().contentRoot()).parent_path() / scenePath;
	if (const auto data = HE::GameLayout::dataDir(); !data.empty())
		candidates[n++] = data / scenePath;
	std::error_code ec;
	for (int i = 0; i < n; ++i)
		if (std::filesystem::exists(candidates[i], ec))
			return additive ? ser.loadAdditive(world, candidates[i], SerializeFormat::JSON, outCreated)
			                : ser.load(world, candidates[i], SerializeFormat::JSON);
	return false;
}

// ── The multiplayer session's hooks into this application (plan §5.4) ────────

Entity GameApplication::spawnReplicatedObject(const std::string& classPath,
                                              const glm::vec3& position,
                                              const glm::vec3& rotationEuler,
                                              HE::Net::Game::PlayerId owner)
{
	if (!m_entityHost.running()) return entt::null;

	const HE::UUID id = contentManager().loadAsset(classPath);
	if (!contentManager().getHorizonCodeClass(id))
	{
		HE_LOG_WARN(Replication, "Spawn of '%s' refused: no such class here. "
		            "Host and client must be running the same project.",
		            classPath.c_str());
		return entt::null;
	}
	// Copied before anything else loads: asset pointers live in a dense vector
	// and resolveClassAsset below loads every ancestor (Memory
	// `asset-pointer-lifetime`).
	const std::string assetPath = classPath;
	const HorizonCode::ResolvedClass rc =
		HorizonCode::resolveClassAsset(contentManager(), assetPath);
	if (!HorizonCode::engineClassIsA(rc.engineBase, "Entity"))
	{
		// Only entities are replicated: an object with no body has nothing a
		// snapshot could carry, and nothing a bind could name.
		HE_LOG_WARN(Replication, "Spawn of '%s' refused: not an Entity class.",
		            assetPath.c_str());
		return entt::null;
	}

	const float pos[3] { position.x, position.y, position.z };
	const float rot[3] { rotationEuler.x, rotationEuler.y, rotationEuler.z };
	const EntityHost::Spawned made = m_entityHost.spawn(assetPath, entt::null, pos, rot);
	if (made.entity == entt::null) return entt::null;

	// OURS only. This is the whole difference between this path and
	// Ctx::createObject: that one registers every PlayerCharacter with the
	// PlayerHost, which is right for a single player and wrong for a session —
	// another player's character would then be driven by OUR keyboard as well.
	if (owner == m_netSession.localPlayer() &&
	    HorizonCode::engineClassIsA(rc.engineBase, "PlayerCharacter"))
		m_playerHost.addCharacter(made.instance);

	return made.entity;
}

void GameApplication::possessLocally(Entity character)
{
	if (character == entt::null) return;
	const HorizonCode::InstanceId inst = m_entityHost.instanceOf(character);
	if (inst == 0)
	{
		HE_LOG_WARN(Replication, "%s", "Told to possess an entity with no class on it; "
		            "prediction drives it, but no controller took it.");
		return;
	}
	// The project's first controller, which is the one the local player uses
	// (PlayerHost::controllers is in spawn order and a session has one local
	// player). A project with no controller at all keeps its pre-possession
	// behaviour: addCharacter above already made the input reach the character.
	const auto& controllers = m_playerHost.controllers();
	if (controllers.empty())
	{
		m_playerHost.addCharacter(inst);
		return;
	}
	HE::impl::player::possess(controllers.front(), inst);
	HE_LOG_INFO(Replication, "%s", "Local controller possessed the character the host assigned");
}

void GameApplication::dispatchNetEvents()
{
	NetGameSession::Event ev;
	while (m_netSession.takeEvent(ev))
		NetEvents::dispatch(ev, &m_gameInstance.runtime(), m_world.get(),
		                    m_scriptContext.get(), &m_scriptInstances);

	// OnRep and the remote calls, after the session events and still before the
	// script tick (plan §6.4, §7.2). Without this line every call would pass all
	// four of the host's checks, be accepted, and then sit in the queue forever.
	NetEvents::drain(m_netSession, &m_gameInstance.runtime(),
	                 [this](Entity e) { return m_entityHost.instanceOf(e); },
	                 m_scriptContext.get(), &m_scriptInstances);
}

void GameApplication::applyNetLaunchArguments()
{
	// The same rows a menu calls, so there is one way to open a session and not
	// two. Parsed off the raw argument list rather than launchArguments(), which
	// is the FILES the app was started with.
	//
	// A bare --host (no port) hosts on the project's Default port, and takes its
	// seats, tick rate and prediction bounds from the same Multiplayer page —
	// which is the point of setProjectDefaults above: a shipped game hosts the
	// way its author set it up, without a command line repeating it.
	std::string joinTarget, joinCode, displayName;
	bool wantHost = false;
	int  hostPort = 0;

	for (const std::string& arg : launchFlags())
	{
		if (arg == "--host") { wantHost = true; }
		else if (arg.rfind("--host=", 0) == 0)
		{
			wantHost = true;
			hostPort = std::atoi(arg.substr(7).c_str());
		}
		else if (arg.rfind("--join=", 0) == 0) joinTarget  = arg.substr(7);
		else if (arg.rfind("--code=", 0) == 0) joinCode    = arg.substr(7);
		else if (arg.rfind("--name=", 0) == 0) displayName = arg.substr(7);
	}
	if (!wantHost && joinTarget.empty()) return;

	HE::impl::Ctx c = apiCtx(m_world.get(), m_physicsWorld.get(), &contentManager());

	if (wantHost)
	{
		if (!HE::impl::net::host(c, hostPort, displayName.empty() ? "Host" : displayName))
		{
			HE_LOG_ERROR(Replication, "--host failed: %s",
			             HE::impl::net::lastError(c).c_str());
			return;
		}
		// AT INFO AND ON PURPOSE: without this line a second process has no way
		// to learn the code, and the two-process run the plan asks for would be
		// a person reading it off a screen. It is the host's own log on the
		// host's own machine — the same secret its own UI shows.
		HE_LOG_INFO(Replication, "--host: listening on port %u, join code %s",
		            m_netSession.boundPort(), m_netSession.joinCode().c_str());
		return;
	}

	// host:port. A bare host means the default port is not guessed — say so
	// rather than connecting somewhere nobody is listening.
	const std::size_t colon = joinTarget.rfind(':');
	if (colon == std::string::npos || colon + 1 >= joinTarget.size())
	{
		HE_LOG_ERROR(Replication, "--join needs host:port, got '%s'", joinTarget.c_str());
		return;
	}
	const std::string address = joinTarget.substr(0, colon);
	const int         port    = std::atoi(joinTarget.substr(colon + 1).c_str());
	if (!HE::impl::net::joinDirect(c, address, port, joinCode,
	                              displayName.empty() ? "Player" : displayName))
		HE_LOG_ERROR(Replication, "--join failed: %s", HE::impl::net::lastError(c).c_str());
}

bool GameApplication::performSceneSwitch(const std::string& scenePath)
{
	// Build the NEW world first: a failed load must leave the running scene
	// untouched (no half-torn-down state).
	auto newWorld = std::make_unique<HorizonWorld>();
	if (!loadSceneInto(*newWorld, scenePath, /*additive=*/false, nullptr))
	{
		HE_LOG_WARN(Core, "%s",
			("GameApplication: scene.load failed — '" + scenePath + "' not found "
			 "(packed entry, project file, exe dir)").c_str());
		return false;
	}
	swapToWorld(std::move(newWorld), scenePath, HE::CancelToken::create());
	return true;
}

void GameApplication::swapToWorld(std::unique_ptr<HorizonWorld> newWorld, const std::string& label,
                                  HE::CancelToken streamToken)
{
	// The old scene's (and its zones') loads that have not started are not
	// wanted any more. Assets the new scene shares with it survive: it asks for
	// them below under its own token. A worker may drop such a load in between —
	// then pollAsyncResults sees the new requester and starts it over.
	m_sceneStreamToken.cancel();
	cancelZoneStreaming();
	m_sceneStreamToken = std::move(streamToken);
	// The old world's cells go with it; the new one starts its own next frame.
	m_cellRuntime.reset();

	// Tear down the old scene: unload event first (handlers still see the world),
	// then scripts (finalizers may touch entities), sounds, zones. The app-level
	// UI (m_widgets, the GameInstance's widgets) is deliberately NOT cleared — it
	// persists across scene switches (a HUD created in OnInit stays up).
	// The level script's instance goes too: the world keeps it past its event, and
	// without the world it would get Fixed Tick in every scene after this one.
	if (m_world)
	{
		const HorizonCode::InstanceId level = m_world->levelScriptInstance();
		m_world->fireLevelUnloaded();
		m_gameInstance.runtime().remove(level);
	}
	m_scriptContext.reset();
	m_scriptInstances.clear();
	WeatherAudio::stop(m_weatherAudio, m_audioEngine);   // the new scene's weather fades in on its own
	m_audioEngine.stopAll();
	HE::impl::scene::clearZones();
	// The segments are keyed by entt::entity of the outgoing m_world; a handle from
	// that registry can alias an unrelated entity in the new one (same reason the
	// entity/animator hosts below are torn down and rebuilt rather than carried over).
	// Re-attaching against the new world on the next OnRender tick is cheap — nothing
	// runs until a landscape is actually near the camera.
	if (m_rvtLandscape)
	{
		m_rvtLandscape->detach();
		m_rvtLandscape.reset();
	}

	// A scene must not inherit the last one's time controls. Whoever loaded a
	// level in slow motion, or from behind a pause menu, meant to leave it —
	// nothing in the new scene knows to lift a scale it never set. elapsed() and
	// frameCount() deliberately keep running: they are session clocks, and a
	// session clock that restarts at every door is not one.
	HE::impl::time::resetControls();

	// A SCENE SWITCH INSIDE A SESSION IS NOT IMPLEMENTED (plan §5.5:
	// kMsgScene/kMsgSceneReady, message ids 214/215 reserved and unused). And it
	// is worse than merely missing: the replication holds entity handles into
	// the world that is about to be replaced, and a handle from the old registry
	// can alias a different entity in the new one. So the session is ended
	// rather than carried across — a visible, explainable outcome instead of
	// two peers quietly disagreeing about what net id 12 is.
	//
	// A FAILED one too: until somebody leaves it, it is still there with its
	// pointers into the old world, and update() keeps following them.
	if (m_netSession.status() != NetGameSession::Status::Idle)
	{
		if (m_netSession.isActive())
			HE_LOG_WARN(Replication, "%s",
			            "Scene switch during a session: the session is ended. Carrying one "
			            "across a scene change is not built yet (plan §5.5).");
		m_netSession.leave();
		dispatchNetEvents();
	}

	// Swap + bring the new scene up exactly like OnInit does for the startup scene.
	m_world = std::move(newWorld);
	m_netSession.setWorld(m_world.get());    // before the scripts below: one may host in its onBeginPlay
	m_camSweep = {};
	m_world->setWidgetManager(&m_widgets);   // keep the app-level UI on the new world
	m_world->setScriptRuntime(&m_gameInstance.runtime());
	setWorld(m_world.get());

	ensureDefaultCamera(*m_world);

	if (m_audioEngine.isInitialized())
		AudioSystem::playOnStart(*m_world, m_audioEngine, &contentManager());

	// Seamlessness comes from the async streaming pipeline: the swap itself is a
	// cheap main-thread deserialize; meshes/textures stream in the background.
	const size_t refCount = streamSceneAssets(*m_world, m_sceneStreamToken);

	startPhysics();
	startScripts();
	// The entity classes belong to the world too — without this the new
	// scene's Entity classes never run, and the old world's instances would
	// linger against entities that no longer exist.
	m_entityHost.end();
	m_entityHost.begin(m_gameInstance.runtime(), *m_world, contentManager());
	// Same reason: the sync instances belong to the world that is going away.
	m_animatorHost.end();
	m_animatorHost.begin(m_gameInstance.runtime(), *m_world, contentManager());
	m_world->fireLevelLoaded();
	HE_LOG_INFO(Core, "%s",
		("GameApplication: switched to scene '" + label + "' ("
		 + std::to_string(refCount) + " asset roots streaming)").c_str());
}

void GameApplication::executeSceneRequests()
{
	using Kind = HE::impl::scene::RequestKind;
	const auto requests = HE::impl::scene::takeRequests();
	for (const auto& r : requests)
	{
		switch (r.kindOf())
		{
		case Kind::Switch:      // full switch — or, hidden, a background PRELOAD
		{
			if (!r.hidden) { performSceneSwitch(r.path); break; }
			auto pending = std::make_unique<HorizonWorld>();
			if (!loadSceneInto(*pending, r.path, /*additive=*/false, nullptr))
			{
				HE_LOG_WARN(Core, "%s",
					("GameApplication: scene.load (hidden) failed — '" + r.path + "' not found").c_str());
				break;
			}
			// Warm the pending scene's assets NOW so the later activate() swap
			// presents without a streaming pop. A level preloaded before it and
			// never activated is replaced: its loads are dropped first.
			if (m_pendingWorld)
				HE_LOG_WARN(Core, "%s",
					("GameApplication: replacing pending scene '" + m_pendingScenePath + "'").c_str());
			m_pendingStreamToken.cancel();
			m_pendingStreamToken = HE::CancelToken::create();
			const size_t refCount = streamSceneAssets(*pending, m_pendingStreamToken);
			m_pendingWorld     = std::move(pending);
			m_pendingScenePath = r.path;
			HE::impl::scene::notePendingLevel(true);
			HE_LOG_INFO(Core, "%s",
				("GameApplication: preloaded scene '" + r.path + "' ("
				 + std::to_string(refCount) + " asset roots streaming) — awaiting activate").c_str());
			break;
		}
		case Kind::Activate:    // activate the preloaded level
		{
			if (!m_pendingWorld)
			{
				HE_LOG_WARN(Core, "%s",
					"GameApplication: scene.activate with no pending scene (load hidden first)");
				break;
			}
			// Not cancelled: the preloaded world becomes the scene and still
			// wants everything it asked for — its token just changes owner.
			swapToWorld(std::move(m_pendingWorld), m_pendingScenePath,
			            std::exchange(m_pendingStreamToken, HE::CancelToken{}));
			m_pendingScenePath.clear();
			HE::impl::scene::notePendingLevel(false);
			break;
		}
		case Kind::Additive:    // additive zone
		{
			if (!m_world) break;
			std::vector<entt::entity> created;
			if (!loadSceneInto(*m_world, r.path, /*additive=*/true, &created))
			{
				HE_LOG_WARN(Core, "%s",
					("GameApplication: scene.loadAdditive failed — '" + r.path + "' not found").c_str());
				break;
			}
			// Register the zone centrally (queries/show/hide/position work off it).
			// Root = the merged scene's fresh sub-root: the created entity parented
			// directly under the world root.
			HE::impl::scene::ZoneInfo info;
			info.path = r.path;
			info.entities.reserve(created.size());
			for (entt::entity e : created) info.entities.push_back((uint32_t)e);
			for (entt::entity e : created)
			{
				const auto* h = m_world->registry().try_get<HierarchyComponent>(e);
				if (h && h->parent == m_world->rootEntity()) { info.root = (uint32_t)e; break; }
			}
			if (info.root == 0 && !created.empty()) info.root = (uint32_t)created.front();
			HE::impl::scene::noteZoneLoaded(r.zone, std::move(info));

			HE::impl::Ctx c = apiCtx(m_world.get(), m_physicsWorld.get(), &contentManager());
			// Placement: move the zone's root to the requested position (zero =
			// as authored; the merge root is a fresh identity entity).
			if (r.pos != glm::vec3(0.0f))
				HE::impl::scene::setZonePosition(c, r.zone, r.pos);
			// Hidden zones load with their renderables invisible until Show Zone.
			if (r.hidden)
				HE::impl::scene::setZoneVisible(c, r.zone, false);

			// A streamed-in zone needs COLLISION, or the player walks through its
			// floor: loadSceneInto only deserialises components, and nothing
			// builds bodies for entities that arrive that way — initialize() ran
			// once at scene start, and step() only reaps what has gone away.
			// `created` already holds every entity of the zone, strays included,
			// so it is one addEntity each rather than a tree walk per root.
			//
			// Placed between the two on purpose: after setZonePosition, so the
			// root's body is built where the zone ends up, and before
			// startScriptsFor, so a zone graph's BeginPlay sees a world it can
			// stand on.
			if (m_physicsWorld)
				for (entt::entity e : created)
					m_physicsWorld->addEntity(*m_world, (uint32_t)e);

			// Stream the merged zone's assets + start its ECS scripts. playOnStart
			// audio is deliberately NOT re-fired (it would restart existing
			// sources); zone audio starts from its scripts/graphs.
			//
			// Only what the zone brought in, under the zone's own token: the
			// rest of the world is already streaming under the scene's, and
			// unloading the zone must drop exactly the zone's loads.
			{
				std::vector<uint32_t> zoneIds;
				zoneIds.reserve(created.size());
				for (entt::entity e : created) zoneIds.push_back((uint32_t)e);
				HE::CancelToken& zoneToken = m_zoneStreamTokens[r.zone];
				zoneToken.cancel();   // the same id loaded again: the old loads are stale
				zoneToken = HE::CancelToken::create();
				streamSceneAssets(*m_world, zoneToken, &zoneIds);
			}
			const int started = startScriptsFor(created);
			HE_LOG_INFO(Core, "%s",
				("GameApplication: zone " + std::to_string(r.zone) + " loaded ('" + r.path +
				 "', " + std::to_string(created.size()) + " entities, " +
				 std::to_string(started) + " scripts" + (r.hidden ? ", hidden" : "") + ")").c_str());
			break;
		}
		case Kind::ZoneVisible: // show/hide a zone (queued so it orders after a load)
		{
			if (!m_world) break;
			HE::impl::Ctx c = apiCtx(m_world.get(), m_physicsWorld.get(), &contentManager());
			HE::impl::scene::setZoneVisible(c, r.zone, r.flag);
			break;
		}
		case Kind::ZonePosition: // move a zone (queued so it orders after a load)
		{
			if (!m_world) break;
			// The physics world travels in the Ctx because setZonePosition needs
			// it: moving the root moves what is DRAWN, while a body is baked once
			// from the pose its entity had when it was built. So the call moves
			// the root AND rebuilds every zone entity that already has physics,
			// at the place it now stands. With a null here that rebuild is
			// skipped and the zone would keep colliding where it was authored.
			HE::impl::Ctx c = apiCtx(m_world.get(), m_physicsWorld.get(), &contentManager());
			HE::impl::scene::setZonePosition(c, r.zone, r.pos);
			break;
		}
		case Kind::UnloadZone:  // unload additive zone
		{
			const HE::impl::scene::ZoneInfo* z = HE::impl::scene::zoneInfo(r.zone);
			if (!z || !m_world) break;
			auto& reg = m_world->registry();
			// Bodies go back in a pass of their OWN, before anything is
			// destroyed. Destroying a zone entity takes its whole subtree with
			// it, so by the time the loop below reaches a child's id that child
			// is already invalid and skipped — most of the zone's colliders
			// would then survive until step()'s sweep noticed them. removeEntity
			// needs no valid handle and is a silent no-op on an unknown id,
			// which is what makes an unconditional first pass the simple answer.
			if (m_physicsWorld)
				for (uint32_t id : z->entities) m_physicsWorld->removeEntity(id);
			int gone = 0;
			for (uint32_t id : z->entities)
			{
				const auto e = (entt::entity)id;
				if (!reg.valid(e)) continue;
				// Drop the per-entity script instance before the entity dies,
				// and what it subscribed to (watchVariable) with it.
				m_scriptInstances.erase(id);
				m_gameInstance.runtime().unwatch(HE::impl::hc::scriptToken(id));
				ScriptApi::destroy(*m_world, id);
				++gone;
			}
			HE::impl::scene::noteZoneUnloaded(r.zone);
			// Loads still queued for the zone are dropped, unless the rest of
			// the world asked for the same asset.
			if (const auto t = m_zoneStreamTokens.find(r.zone); t != m_zoneStreamTokens.end())
			{
				t->second.cancel();
				m_zoneStreamTokens.erase(t);
			}
			HE_LOG_INFO(Core, "%s",
				("GameApplication: zone " + std::to_string(r.zone) + " unloaded ("
				 + std::to_string(gone) + " entities)").c_str());
			break;
		}
		}
	}
}

int GameApplication::startScriptsFor(const std::vector<entt::entity>& entities)
{
	if (!m_world) return 0;
	// A streamed-in zone carries both kinds of code, so both hosts get the
	// new entities — the Lua/Python one and the HorizonCode one. Missing the
	// second is how a zone's Entity classes would silently never run.
	int started = m_entityHost.bindFor(entities);
	if (m_scriptContext)
		started += m_scriptContext->startScriptsFor(entities, contentManager(), m_scriptInstances);
	return started;
}

void GameApplication::startPhysics()
{
	if (!m_world) return;
	// Rebuilt, never reused: the bodies belong to the world that is going
	// away, and a stale contact from it would report entity ids the new
	// world knows nothing about.
	m_physicsWorld = std::make_unique<PhysicsWorld>();
	// BEFORE initialize(): mesh and convex-hull colliders are cut from the
	// entity's mesh asset, and without a content manager to hand it over they
	// fall back to a box — a house that collides as a crate. PhysicsWorld says
	// so at ERROR, which in the editor reaches the notification centre; a
	// packaged game has nothing but its log file, so this line is the only
	// thing standing between a shipped level and crate-shaped houses.
	m_physicsWorld->setContentManager(&contentManager());
	// The project's collision matrix, from project.hcfg. BEFORE initialize() for
	// the same reason as the line above it: initialize() is what puts every body
	// into its channel, so a matrix arriving afterwards would leave the opening
	// scene colliding the way an unconfigured project does. Default-constructed
	// when the build predates the field — everything collides, which is how this
	// engine behaved before channels existed.
	m_physicsWorld->setCollisionLayers(m_config.collisionLayers);
	// The project's gravity (Config/ProjectSettings.json). Before initialize()
	// too — setGravity wakes every body, and there is nothing to wake yet.
	// The rate half of that page is m_projectSettings.physics.fixedDt(), read
	// where the accumulator steps.
	m_physicsWorld->setGravity(m_projectSettings.physics.gravity);
	// How many threads a step uses (Thema 178): the project's word, 0 = automatic.
	// HE_PHYSICS_THREADS in the environment still wins. Before initialize() as well,
	// so the first step already runs on the right number.
	m_physicsWorld->setThreadCount(m_projectSettings.physics.threads);
	// The time budget for the work around the step (Thema 178 step 3), likewise.
	m_physicsWorld->setBudget({ m_projectSettings.physics.budgetMs,
	                            static_cast<uint32_t>(m_projectSettings.physics.eventsPerPoll) });
	// Nothing falls through a floor that is not there: whatever could fall is held
	// while the cell under it is not built (a cell going out, or still coming in).
	// Asked at call time, so it follows the streamer through scene changes: an
	// inactive streamer (no cells in this scene) holds nothing. The second function
	// is that same fact as a cheap question, so a world without cells does not ask
	// the first one about every dynamic body in every step.
	m_physicsWorld->setRegionHold([this](const glm::vec3& p)
	{
		return m_world && HE::cellHolds(m_cellRuntime.streamer(), *m_world, p);
	}, [this]
	{
		return m_cellRuntime.active();
	});
	{
		const HE::StartupPart part("physics world");
		m_physicsWorld->initialize(*m_world);
	}
	// Every runtime spawn goes through the entity host, so it is the host that
	// has to know where bodies are built. Set HERE rather than at the two call
	// sites because this function is the only place the physics world is
	// replaced — including on a scene switch, where a host still pointing at the
	// previous one would spawn into freed memory.
	m_entityHost.setPhysicsWorld(m_physicsWorld.get());
	m_physicsAccum = 0.0f;
	m_fixedTickAccum = 0.0f;
}

void GameApplication::startScripts()
{
	if (!m_world) return;
	m_scriptContext = std::make_unique<ScriptContext>(*m_world);
	m_scriptContext->setPhysicsWorld(m_physicsWorld.get());
	m_scriptContext->setContentManager(&contentManager());
	// The same meaning of "quit" the HorizonCode services bind in OnInit: the
	// shipped game IS the application, so Engine.Platform.App.quit leaves the loop for
	// real. Bound BEFORE the scripts start — an onStart may already call it.
	m_scriptContext->setQuitHandler([this]{ Quit(); });
	// What a text script cannot reach on its own. Lua and Python build their own
	// HE::impl::Ctx from world/physics/content alone, so without this the rows
	// behind audio.*, the runtime and the entity host answer with their neutral
	// default and say nothing — and entity.spawnClass would be dead in exactly
	// the two languages it was added for. Bound BEFORE the scripts start, like
	// the quit hook: an onStart may already spawn.
	{
		ScriptContext::HostServices hs;
		hs.audio         = &m_audioEngine;
		hs.entities      = &m_entityHost;
		hs.runtime       = &m_gameInstance.runtime();
		hs.createObject  = g_host.createObject;   // the same lambdas HorizonCode uses
		hs.destroyObject = g_host.destroyObject;
		hs.antiCheat     = &m_antiCheat;
		hs.net           = &m_netSession;
		hs.bindCtx       = bindHostCtx;      // window, tray, menu, notifications
		m_scriptContext->setHostServices(std::move(hs));
	}

	const int started = m_scriptContext->startWorldScripts(contentManager(), m_scriptInstances);
	if (started > 0)
		HE_LOG_INFO(Core, "%s",
			("GameApplication: started " + std::to_string(started) + " ECS script(s)").c_str());
}

void GameApplication::updateScripts(float dt)
{
	if (!m_scriptContext || dt <= 0.0f) return;
	HE_PROFILE_SCOPE_N("ScriptUpdate");
	const HE::StartupPart part("the scripts' update");
	for (auto& [entityId, instId] : m_scriptInstances)
		m_scriptContext->callOnUpdate(instId, dt);
}

HE::UIWindowHit GameApplication::frameHitAt(int pointX, int pointY)
{
	if (!m_customFrame) return HE::UIWindowHit::Normal;
	SDL_Window* w = window() ? window()->GetNativeWindow() : nullptr;
	if (!w) return HE::UIWindowHit::Normal;

	// SDL asks in window points; the widget tree lays out and hit-tests in
	// drawable pixels. On a Retina display those differ by two, and skipping
	// this line would put the title bar at half its height — the same class of
	// mistake F2 found twice.
	int ww = 1, wh = 1, pw = 1, ph = 1;
	SDL_GetWindowSize(w, &ww, &wh);
	SDL_GetWindowSizeInPixels(w, &pw, &ph);
	const float sx = ww > 0 ? static_cast<float>(pw) / ww : 1.0f;
	const float sy = wh > 0 ? static_cast<float>(ph) / wh : 1.0f;

	return m_widgets.windowHitAt(static_cast<float>(pw), static_cast<float>(ph),
	                             pointX * sx, pointY * sy,
	                             kFrameBorderPoints * sx);
}

bool GameApplication::menuShortcutFromKey(const SDL_KeyboardEvent& key)
{
	if (!m_world) return false;

	// The name comes from the SCANCODE with no modifiers, not from the keycode
	// in the event. The keycode is what the layout says the key produces right
	// now, so Shift+2 arrives as "quotedbl" on a German keyboard and Ctrl+Alt+Q
	// as something else again on the layouts that put a character there — a
	// chord written "Ctrl+Shift+2" would then match on one keyboard and not on
	// the next. The scancode is the physical key, and the unmodified keycode is
	// the name a person would write for it.
	const SDL_Keycode plain = SDL_GetKeyFromScancode(key.scancode, SDL_KMOD_NONE, false);
	const char* name = SDL_GetKeyName(plain);
	if (!name || !*name) return false;

	// Cmd and Ctrl are one flag here, exactly as they are in the text-editing
	// keys above: an application says Ctrl+S once and gets Cmd+S on a Mac.
	return m_world->widgets().fireMenuShortcut(
		name,
		(key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0,
		(key.mod & SDL_KMOD_SHIFT) != 0,
		(key.mod & SDL_KMOD_ALT) != 0);
}

void GameApplication::updateUIInput()
{
	if (!m_world) return;

	SDL_Window* const primary = window() ? window()->GetNativeWindow() : nullptr;
	float mx = 0.0f, my = 0.0f;
	SDL_MouseButtonFlags buttons = SDL_GetMouseState(&mx, &my);

	// ── Which window are those coordinates in? ───────────────────────────────
	// SDL_GetMouseState reports relative to the window the mouse is OVER, so
	// the size and the scale have to come from that window too — on a second
	// monitor with a different setting, taking the main window's numbers puts
	// every click somewhere else entirely. Off every window of ours (or no
	// second window at all) means the main one, which is what it always was.
	SDL_Window* w = SDL_GetMouseFocus();
	uint32_t uiWindow = 0;
	if (w && w != primary)
	{
		const uint32_t sid = SDL_GetWindowID(w);
		if (getWindow(HE::WindowHandle{ sid })) uiWindow = sid;
		else                                    w = primary;   // not one of ours
	}
	else
		w = primary;

	// The UI pass renders at drawable resolution; SDL reports the mouse in
	// window points — rescale (HiDPI).
	int ww = 1, wh = 1, pw = 1, ph = 1;
	if (w)
	{
		SDL_GetWindowSize(w, &ww, &wh);
		SDL_GetWindowSizeInPixels(w, &pw, &ph);
	}
	const float sx = ww > 0 ? static_cast<float>(pw) / ww : 1.0f;
	const float sy = wh > 0 ? static_cast<float>(ph) / wh : 1.0f;

	// HE_GAME_POINTER=<fx>,<fy>,<down>,<up>: a witness mouse for a run nobody sits at (a hidden window has
	// none). The cursor is shown, as a game's own menu would have it, and rests at that fraction of the
	// window; the left button goes down on frame <down>, up on frame <up>, and two frames later the mouse
	// is off in the corner, so what the click left behind is not mixed with a hover. Only the raw mouse is
	// replaced: capture, input mode and the hit test below are the game's own.
	// A fifth field of 1 (…,<up>,1) leaves the mouse captive instead: then only the button is the witness's,
	// and what it clicks is whatever the middle of the picture looks at.
	struct WitnessPointer { bool on = false; float fx = 0.0f, fy = 0.0f; int down = 0, up = 0, captive = 0; };
	static const WitnessPointer s_witness = [] {
		WitnessPointer p;
		const char* e = std::getenv("HE_GAME_POINTER");
		p.on = e && std::sscanf(e, "%f,%f,%d,%d,%d", &p.fx, &p.fy, &p.down, &p.up, &p.captive) >= 4;
		return p;
	}();
	if (s_witness.on)
	{
		if (m_mouseCaptured && !s_witness.captive) setMouseCaptured(false);
		const int  frame = static_cast<int>(m_frameIndex);
		const bool away  = frame >= s_witness.up + 2;
		mx = away ? 0.0f : s_witness.fx * ww;
		my = away ? 0.0f : s_witness.fy * wh;
		buttons = frame >= s_witness.down && frame < s_witness.up ? SDL_BUTTON_LMASK : 0;
	}
	// HE_GAME_PAD=<button>,<down>,<up>[:<button>,<down>,<up>…]: the same for a controller. A virtual pad is
	// attached (SDL announces it like a real one, and Input opens it like a real one) and each SDL gamepad
	// button is held from frame <down> to frame <up>. Everything after SDL is the game's own path.
	struct WitnessPad { SDL_Joystick* stick = nullptr; struct Press { int button, down, up; }; std::vector<Press> presses; };
	static const WitnessPad s_witnessPad = [] {
		WitnessPad p;
		const char* e = std::getenv("HE_GAME_PAD");
		WitnessPad::Press press{};
		for (int used = 0; e && std::sscanf(e, "%d,%d,%d%n", &press.button, &press.down, &press.up, &used) == 3; )
		{
			p.presses.push_back(press);
			e += used;
			if (*e == ':') ++e;
		}
		if (p.presses.empty()) return p;
		// A window nobody sees never has the focus, and SDL drops pad input for an application in the
		// background. Only with the witness: a real game in the background should stay deaf.
		SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
		SDL_VirtualJoystickDesc desc;
		SDL_INIT_INTERFACE(&desc);
		desc.type     = SDL_JOYSTICK_TYPE_GAMEPAD;
		desc.naxes    = SDL_GAMEPAD_AXIS_COUNT;
		desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
		desc.button_mask = (1u << SDL_GAMEPAD_BUTTON_COUNT) - 1u;   // every one of them is there
		desc.axis_mask   = (1u << SDL_GAMEPAD_AXIS_COUNT) - 1u;
		p.stick = SDL_OpenJoystick(SDL_AttachVirtualJoystick(&desc));
		if (!p.stick) HE_LOG_WARN(Input, "HE_GAME_PAD: no virtual pad (%s)", SDL_GetError());
		return p;
	}();
	if (s_witnessPad.stick)
		for (const WitnessPad::Press& p : s_witnessPad.presses)
		{
			const int frame = static_cast<int>(m_frameIndex);
			SDL_SetJoystickVirtualButton(s_witnessPad.stick, p.button, frame >= p.down && frame < p.up);
		}

	// The system scaling, asked fresh every frame rather than watched for
	// SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED: it is one cheap call, and it is
	// right the frame the window is dragged onto a second monitor with a
	// different setting. This is what a ConstantPixel canvas lays out in, and
	// it is NOT the sx/sy above — that pair converts window points to pixels
	// (macOS Retina), this one also carries what Windows and X11 call the
	// content scale, where the points ARE pixels and only the scale says 200%.
	// …for THIS window. Two windows on two monitors have two of these, and the
	// one that matters is the one the pointer is in.
	m_widgets.setDisplayScale(uiWindow, w ? SDL_GetWindowDisplayScale(w) : 1.0f);
	// What the screen cuts off (a notch in fullscreen): the main window's, in
	// pixels, asked every frame for the same reason. A SafeArea element reads it.
	{
		int mw = 0, mh = 0, mpw = 0, mph = 0;
		SDL_Rect safe{};
		if (primary && SDL_GetWindowSize(primary, &mw, &mh) && mw > 0 && mh > 0 &&
		    SDL_GetWindowSizeInPixels(primary, &mpw, &mph) && SDL_GetWindowSafeArea(primary, &safe))
		{
			const float px = static_cast<float>(mpw) / mw, py = static_cast<float>(mph) / mh;
			m_widgets.setSafeInsets(safe.x * px, safe.y * py,
			                        (mw - safe.x - safe.w) * px, (mh - safe.y - safe.h) * py);
		}
	}

	// While the fly-look holds the mouse captive there is no visible cursor —
	// hover states clear and nothing ON THE SCREEN is clickable (Esc releases the
	// mouse). A widget in the world still is: the middle of the picture is the
	// crosshair, and it points at plates (`crosshair` below).
	//
	// Game-only routing joins that condition rather than skipping this function:
	// processPointer still has to RUN with an invalid pointer, because that is
	// what clears a hover the UI is already showing. Returning early would leave
	// the last hovered button lit for as long as the mode lasts.
	const bool uiTakesInput = HE::impl::input::mode() != HE::impl::input::Mode::GameOnly;
	// …and an edge drag owns the pointer while it lasts, the same way the
	// fly-look does: the mouse is sizing the window, not pointing at anything in
	// it, and a slider under the edge that starts following it would be the UI
	// answering a gesture that was never aimed at it.
	// Under the loading picture there is no pointer either: a menu behind it must not
	// light up (and click its hover sound) for a mouse that rests there.
	const bool pointerValid = !m_mouseCaptured && w != nullptr && uiTakesInput &&
	                          !m_frameResize.active() && !loadingScreenUp();
	// A rebind that is listening owns every button — mouse, keys and pad alike
	// (input.rebindBegin). The UI keeps its hover but hears no press, no Back,
	// no Tab, no navigation: otherwise the South press or click being captured
	// would also activate the focused "Rebind" button and start the next one.
	// What is pressed at the loading picture is treated the same.
	const bool rebinding = HE::impl::input::isRebinding() || m_inputCovered;
	const bool uiLmb = (buttons & SDL_BUTTON_LMASK) != 0 && !rebinding;
	const bool uiRmb = (buttons & SDL_BUTTON_RMASK) != 0 && !rebinding;

	// Widget pointer input first — widgets draw on top of entity UI. The answer
	// ("the pointer is on something clickable") is kept, not dropped: it is what
	// masks the mouse buttons out of gameplay next frame, so pressing a menu
	// button does not also fire the weapon behind it.
	// The main window also looks into the world: a widget on a plate there
	// (WorldWidgetComponent) is pointed at through the camera.
	// With the mouse captive that pointer is the middle of the picture and is
	// for the plates alone: a first-person game presses the button on a sign by
	// looking at it and clicking.
	const bool crosshair = m_mouseCaptured && uiTakesInput && !m_frameResize.active();
	m_uiWantsPointer = uiWindow == 0u
		? HE::processWorldWidgetPointer(*m_world, m_physicsWorld.get(), nullptr,
		                                static_cast<float>(pw), static_cast<float>(ph),
		                                crosshair ? pw * 0.5f : mx * sx, crosshair ? ph * 0.5f : my * sy,
		                                uiLmb, pointerValid || crosshair, uiRmb, crosshair)
		: m_world->widgets().processPointer(uiWindow,
		                                    static_cast<float>(pw), static_cast<float>(ph),
		                                    mx * sx, my * sy,
		                                    uiLmb, pointerValid, uiRmb);

	// Tell the OS where the focused field is, so an input method opens its
	// candidate list beside it instead of in the corner of the screen. Pushed
	// every frame a field is focused: the field can move (a scrolled list, a
	// resized window), and SDL only remembers what it was last told.
	// The window the field is IN, which is the one the pointer just wrote to.
	if (SDL_Window* win = w)
	{
		HE::UIWidgetRect fieldRect{};
		if (m_world->widgets().focusedFieldRect(static_cast<float>(pw),
		                                        static_cast<float>(ph), fieldRect))
		{
			// Back to window points: SDL wants the rect in the same space it
			// reports the mouse in, and the UI works in drawable pixels.
			const SDL_Rect area{
				static_cast<int>(fieldRect.x / (sx > 0.0f ? sx : 1.0f)),
				static_cast<int>(fieldRect.y / (sy > 0.0f ? sy : 1.0f)),
				static_cast<int>(fieldRect.w / (sx > 0.0f ? sx : 1.0f)),
				static_cast<int>(fieldRect.h / (sy > 0.0f ? sy : 1.0f)) };
			SDL_SetTextInputArea(win, &area, 0);
		}
	}

	// A double-click selects the word under it, a triple-click the whole line.
	// Consumed here rather than in OnEvent so it reuses the pointer arithmetic
	// above instead of a second, drifting copy of it. The press that came with
	// the same click already focused the field and put the caret there.
	if (pointerValid && !rebinding && m_uiClickCount >= 2)
	{
		if (m_uiClickCount == 2)
		{
			// Text first, then the things for which a double-click means "open
			// this": a list row. One gesture, one meaning per thing it lands on.
			if (!m_world->widgets().selectWordAtPointer(static_cast<float>(pw),
			                                            static_cast<float>(ph),
			                                            mx * sx, my * sy))
				m_world->widgets().activateAtPointer(static_cast<float>(pw),
				                                     static_cast<float>(ph), mx * sx, my * sy);
		}
		else
			m_world->widgets().selectAllFocused();
	}
	m_uiClickCount = 0;

	// The wheel goes to a scroll box under the cursor first; what it does not
	// consume stays available to whatever else reads the wheel this frame.
	if (pointerValid)
	{
		const float wheel = input().mouse().wheel;
		if (wheel != 0.0f)
			m_world->widgets().processWheel(static_cast<float>(pw), static_cast<float>(ph),
			                                mx * sx, my * sy, wheel);
	}

	// Show the cursor the hovered widget element requested (default = arrow).
	if (pointerValid) HE::applyUICursor(m_world->widgets().hoverCursor());

	// ── …and the edge cursors of a borderless window, on the one platform ────
	// Windows, X11 and Wayland set the resize cursor themselves the moment the
	// hit test names an edge — doing it a second time from here would fight
	// them. macOS reads only SDL_HITTEST_DRAGGABLE and never touches the cursor,
	// so an edge there would look like ordinary content right up until it moved.
	// AFTER applyUICursor, because on an edge the frame outranks whatever the
	// element under it wanted.
#if defined(__APPLE__)
	// Main window only: the borderless frame is the application's own chrome,
	// and a tool window has the system's title bar like everything else.
	if (m_customFrame && uiWindow == 0 && w && !m_mouseCaptured)
	{
		const HE::UIWindowHit fh = m_frameResize.active()
			? m_frameResize.edge()
			: frameHitAt(static_cast<int>(mx), static_cast<int>(my));
		if (HE::uiWindowHitIsResize(fh))
			HE::applyUICursor(HE::uiWindowHitCursor(fh));
	}
#endif

	// ── Keyboard / gamepad menu navigation ───────────────────────────────────
	// A menu has to be usable without a mouse. Arrow keys and the pad's D-Pad
	// move the focus, Enter/Space and the south button activate it. Not routed
	// while a text field has the keyboard: there the arrows belong to the text.
	// ── Back, and NOT behind the text-field gate ─────────────────────────────
	// isEditingText() is "something has the keyboard", and showModal gives
	// the keyboard to the dialog by construction — so putting this inside the
	// block below would switch it off at exactly the moment a dialog is up. It
	// also has to work WHILE typing: cancelling a dialog from inside its own
	// input field is what Escape means everywhere.
	if (uiTakesInput)
	{
		// While a rebind listens the edges are still TRACKED (the *Prev stay
		// current) but not acted on — a button captured and then released must
		// not look like a fresh press to the menu the moment the capture ends.
		const bool back = input().isGamepadButtonDown(SDL_GAMEPAD_BUTTON_EAST);
		if (back && !m_uiBackPrev && !rebinding) m_world->widgets().closeTopLayer();
		m_uiBackPrev = back;

		// Tab is the other way through a form, and it belongs OUTSIDE the gate
		// below for the same reason Escape does: it has to work while a text
		// field has the keyboard, because leaving that field is exactly what it
		// is for. Shift+Tab goes back.
		const bool tab = input().IsKeyDown(SDL_SCANCODE_TAB);
		if (tab && !m_uiTabPrev && !rebinding)
		{
			const bool back2 = input().IsKeyDown(SDL_SCANCODE_LSHIFT) ||
			                   input().IsKeyDown(SDL_SCANCODE_RSHIFT);
			m_world->widgets().focusNext(back2, static_cast<float>(pw),
			                             static_cast<float>(ph));
		}
		m_uiTabPrev = tab;
	}
	// The arrows reach the widgets when no text field has the keyboard — or when
	// a list hangs open, because then they belong to the list whatever else has
	// the focus. That second half is what makes a dropdown opened from beside a
	// text field navigable at all.
	if (uiTakesInput && (!m_world->widgets().isEditingText() ||
	                     m_world->widgets().hasOpenDropdown()))
	{
		Input& in = input();
		using Nav = WidgetManager::NavDir;
		// Held state only reaches here, so the edges are tracked in m_uiNavPrev:
		// holding Down must step ONE entry, not run through the whole menu.
		const struct { Nav dir; SDL_Scancode key; SDL_GamepadButton pad; } kNav[] = {
			{ Nav::Up,    SDL_SCANCODE_UP,    SDL_GAMEPAD_BUTTON_DPAD_UP    },
			{ Nav::Down,  SDL_SCANCODE_DOWN,  SDL_GAMEPAD_BUTTON_DPAD_DOWN  },
			{ Nav::Left,  SDL_SCANCODE_LEFT,  SDL_GAMEPAD_BUTTON_DPAD_LEFT  },
			{ Nav::Right, SDL_SCANCODE_RIGHT, SDL_GAMEPAD_BUTTON_DPAD_RIGHT },
		};
		uint8_t now = 0;
		for (int i = 0; i < 4; ++i)
			if (in.IsKeyDown(kNav[i].key) || in.isGamepadButtonDown(kNav[i].pad))
				now |= static_cast<uint8_t>(1u << i);
		if (in.IsKeyDown(SDL_SCANCODE_RETURN) || in.IsKeyDown(SDL_SCANCODE_SPACE) ||
		    in.isGamepadButtonDown(SDL_GAMEPAD_BUTTON_SOUTH))
			now |= 1u << 4;

		const uint8_t edges = rebinding ? uint8_t(0) : static_cast<uint8_t>(now & ~m_uiNavPrev);
		m_uiNavPrev = now;
		for (int i = 0; i < 4; ++i)
			if (edges & (1u << i))
			{
				m_world->widgets().navigate(kNav[i].dir, static_cast<float>(pw),
				                            static_cast<float>(ph));
				break;
			}
		if (edges & (1u << 4)) m_world->widgets().activateFocused();
		// The left stick walks the focus too, diagonals included — but only
		// while the UI has the input to itself: with the game also listening
		// the stick is the character's.
		if (!rebinding && HE::impl::input::mode() == HE::impl::input::Mode::UIOnly)
			m_world->widgets().navigateStick(in.gamepadAxisFiltered(SDL_GAMEPAD_AXIS_LEFTX),
			                                 in.gamepadAxisFiltered(SDL_GAMEPAD_AXIS_LEFTY),
			                                 static_cast<float>(pw), static_cast<float>(ph));
	}

	std::vector<UIInputSystem::PointerEvent> events;
	UIInputSystem::update(*m_world, m_uiInput,
	                      static_cast<float>(pw), static_cast<float>(ph),
	                      mx * sx, my * sy,
	                      uiLmb, pointerValid,
	                      events);

	if (!m_scriptContext) return;
	for (const auto& ev : events)
	{
		auto it = m_scriptInstances.find(ev.entity);
		if (it == m_scriptInstances.end()) continue;
		const UIScriptEvent se =
			ev.type == UIInputSystem::PointerEvent::Type::Click ? UIScriptEvent::Click :
			ev.type == UIInputSystem::PointerEvent::Type::HoverEnter ? UIScriptEvent::HoverEnter
			                                                         : UIScriptEvent::HoverExit;
		m_scriptContext->callOnUIEvent(it->second, se);
	}
}

void GameApplication::OnSuspend(bool suspended)
{
	// The loop no longer ticks, so the mixer would hold the last voices forever.
	m_audioEngine.setDeviceRunning(!suspended);
}

void GameApplication::setMouseCaptured(bool captured)
{
	m_mouseCaptured = captured;
	SDL_Window* w = window() ? window()->GetNativeWindow() : nullptr;
	if (!w) return;
	// Relative mode alone doesn't reliably hide the OS cursor on SDL3/macOS,
	// so drive the cursor visibility explicitly (mirrors the editor's fly-look).
	// A touch device (one with an on-screen keyboard) without a real mouse: touches
	// arrive as emulated mouse events, and relative mode would pin their position,
	// so every UI tap would land in the same spot.
	const bool touchOnly = SDL_HasScreenKeyboardSupport() && !SDL_HasMouse();
	SDL_SetWindowRelativeMouseMode(w, captured && !touchOnly);
	if (captured)
	{
		SDL_HideCursor();
		// Drop any relative motion accumulated while released so the first
		// look-frame after (re)capture doesn't jump by a stale delta.
		SDL_GetRelativeMouseState(nullptr, nullptr);
	}
	else SDL_ShowCursor();
}

Entity GameApplication::possessedCharacterEntity() const
{
	// Ask POSSESSION, not spawn order. Characters come out of the game's own
	// Create Object now, so "the first character that exists" could be an NPC,
	// a corpse or a spawn the player never took — the camera has to follow the
	// one a controller is actually steering.
	for (const HorizonCode::InstanceId ctrl : m_playerHost.controllers())
	{
		const HorizonCode::InstanceId pawn = HE::impl::player::possessed(ctrl);
		if (pawn == 0) continue;
		const Entity e = m_entityHost.entityOf(pawn);
		if (e != entt::null) return e;
	}
	return entt::null;
}

void GameApplication::updateCameraController(float dt)
{
	if (!m_mouseCaptured || !m_world || dt <= 0.0f) return;

	// A cutscene holds the camera: it cuts, blends and poses it in the animation
	// phase, and neither the rig nor free flight may touch it until it hands the
	// view back (SequenceSystem.h, "Camera and input").
	if (SequenceSystem::ownsCamera(m_world->registry())) return;

	// The cursor is parked back at this window's centre every frame — but only
	// while WE have focus, so an alt-tabbed game never yanks the cursor away from
	// another app.
	SDL_Window* warpWin = window() ? window()->GetNativeWindow() : nullptr;
	if (warpWin && !(SDL_GetWindowFlags(warpWin) & SDL_WINDOW_INPUT_FOCUS)) warpWin = nullptr;
	// Touch-only (a phone): the warp would move the touch-emulated mouse to the
	// centre, and the finger's next motion would then read as one huge jump.
	if (SDL_HasScreenKeyboardSupport() && !SDL_HasMouse()) warpWin = nullptr;

	// A camera rig wins when the scene has one it can actually drive. Only when
	// it cannot — no rig camera, or a target that does not resolve — does the
	// built-in free flight take over, so a scene without a rig behaves exactly
	// as it always did.
	HE::CameraLookInput look;
	look.mouse  = input().mouse();
	// The camera follows player 1's character, so it turns with player 1's
	// stick: every pad merged in single player, slot 0 once there are several
	// local players (PlayerHost::devicesOf).
	const int lookSlot = m_playerHost.devicesOf(0).gamepadSlot;
	look.stickX = input().gamepadAxisFiltered(SDL_GAMEPAD_AXIS_RIGHTX, lookSlot);
	look.stickY = input().gamepadAxisFiltered(SDL_GAMEPAD_AXIS_RIGHTY, lookSlot);
	look.dt     = dt;
	if (HE::CameraRigController::update(*m_world, look,
	                                    possessedCharacterEntity(),
	                                    m_physicsWorld.get()).driven)
	{
		// The rig path has to park the cursor itself. With relative mode engaged
		// this is a pure internal position update, but when it is NOT engaged (a
		// focus transition, a platform quirk) the OS cursor drifts and the look
		// stalls at the screen edge. FlyCameraController does this for its own
		// path; without it here a scene with a rig would lose a safety net that a
		// scene without one has.
		if (warpWin)
		{
			int ww = 0, wh = 0;
			SDL_GetWindowSize(warpWin, &ww, &wh);
			SDL_WarpMouseInWindow(warpWin, ww * 0.5f, wh * 0.5f);
		}
		return;
	}

	HE::FlyCameraController::update(m_world->registry(), input(), dt, warpWin);
}

bool GameApplication::OnEvent(const SDL_Event& event)
{
	// ── Resizing a borderless window at its edges (plan F3) ──────────────────
	// First in this function, and consuming: a press on an edge is a press on
	// the window's frame, and nothing behind the frame may see it.
	//
	// This runs on macOS and nowhere else, without a single #ifdef. Windows,
	// X11 and Wayland take the RESIZE_* answer out of the hit test, size the
	// window themselves and swallow the press while doing it — so on those three
	// the button-down below simply never arrives, and the same code is dead by
	// construction rather than by a platform switch that could go stale.
	if (m_customFrame)
	{
		if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.button == SDL_BUTTON_LEFT)
		{
			const HE::UIWindowHit hit = frameHitAt(static_cast<int>(event.button.x),
			                                       static_cast<int>(event.button.y));
			if (HE::uiWindowHitIsResize(hit))
			{
				SDL_Window* fw = window() ? window()->GetNativeWindow() : nullptr;
				if (fw)
				{
					HE::UIWindowRect r{};
					SDL_GetWindowPosition(fw, &r.x, &r.y);
					SDL_GetWindowSize(fw, &r.w, &r.h);
					// The DESKTOP position, not the one in the event: the whole
					// point of dragging the left edge is that the pointer leaves
					// the window, and a window-relative position stops moving
					// exactly when the window starts to.
					float gx = 0.0f, gy = 0.0f;
					SDL_GetGlobalMouseState(&gx, &gy);
					m_frameResize.begin(hit, r, static_cast<int>(gx), static_cast<int>(gy));
					// A double-click on the edge is a resize that started twice,
					// not a word being selected somewhere behind it.
					m_uiClickCount = 0;
					return true;
				}
			}
		}
		else if (m_frameResize.active())
		{
			if (event.type == SDL_EVENT_MOUSE_MOTION)
			{
				float gx = 0.0f, gy = 0.0f;
				SDL_GetGlobalMouseState(&gx, &gy);
				const HE::UIWindowRect r = m_frameResize.update(
					static_cast<int>(gx), static_cast<int>(gy),
					kFrameMinPoints.w, kFrameMinPoints.h);
				if (SDL_Window* fw = window() ? window()->GetNativeWindow() : nullptr)
				{
					// Position first, then size: growing to the left is the
					// window moving AND growing, and doing it the other way
					// round makes the far edge jitter by one frame's delta.
					SDL_SetWindowPosition(fw, r.x, r.y);
					SDL_SetWindowSize(fw, r.w, r.h);
				}
				return true;
			}
			if (event.type == SDL_EVENT_MOUSE_BUTTON_UP && event.button.button == SDL_BUTTON_LEFT)
			{
				m_frameResize.end();
				return true;
			}
		}
	}

	// Escape while a rebind listens cancels THAT and nothing else. Ahead of
	// every other Escape meaning below (leave a field, close the menu, give the
	// mouse back): all of those consume the key before Input sees it, so the
	// capture's own Escape check would never fire, and the player would lose
	// the settings menu they were rebinding in.
	if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat &&
	    event.key.key == SDLK_ESCAPE && HE::impl::input::isRebinding())
	{
		HE::impl::input::rebindCancel();
		return true;
	}

	// A double- or triple-click on a text field selects a word or the line.
	// Only the COUNT is taken here; where the pointer was is worked out in
	// updateUIInput, which already does that arithmetic once.
	if (event.type == SDL_EVENT_MOUSE_BUTTON_DOWN && event.button.button == SDL_BUTTON_LEFT &&
	    event.button.clicks >= 2)
		m_uiClickCount = event.button.clicks;

	// OS window focus → GameInstance OnWindowFocusChanged (while running), and —
	// when the project asks for it — the FocusLost pause reason.
	//
	// The event stays regardless of the switch: a project that already built a
	// graph on OnWindowFocusChanged keeps it, and gets to do more than freeze
	// (open its own menu, mute the mixer). The reason is its own channel, so a
	// script that resumes while the window is still in the background does not
	// accidentally lift this one, and this one does not lift the script's.
	// The reason itself is set in OnRender, from m_focusLost.
	if (event.type == SDL_EVENT_WINDOW_FOCUS_GAINED)
	{
		m_focusLost = false;
		if (m_gameInstance.setWindowFocus(true))
			PlatformEvents::focusChanged(true, m_scriptContext.get(), &m_scriptInstances);
	}
	else if (event.type == SDL_EVENT_WINDOW_FOCUS_LOST)
	{
		m_focusLost = true;
		if (m_gameInstance.setWindowFocus(false))
			PlatformEvents::focusChanged(false, m_scriptContext.get(), &m_scriptInstances);
	}

	// The desktop switched between light and dark while we were running. An
	// application set to "System" follows it now rather than at the next start —
	// that is the entire difference between the setting and a once-at-boot
	// reading. Outside every gate below: the desktop's theme has nothing to do
	// with whether a text field happens to be open, and it sat inside that gate
	// long enough to mean the setting only worked while someone was typing.
	if (event.type == SDL_EVENT_SYSTEM_THEME_CHANGED)
	{
		const SDL_SystemTheme sys = SDL_GetSystemTheme();
		if (sys == SDL_SYSTEM_THEME_LIGHT)
			m_widgets.setSystemThemeMode(HE::UIThemeMode::Light);
		else if (sys == SDL_SYSTEM_THEME_DARK)
			m_widgets.setSystemThemeMode(HE::UIThemeMode::Dark);
		return true;
	}

	// ── Files dragged in from the desktop (docs/he-apps-plan.md B7) ──────────
	// SDL reports one drag as four kinds of event: it entered the window, it
	// moved, here is a file, it is over. The files arrive one at a time BEFORE
	// the end, so they are collected and delivered when the gesture finishes —
	// dropping three files is one drop, not three.
	if (event.type == SDL_EVENT_DROP_BEGIN || event.type == SDL_EVENT_DROP_POSITION ||
	    event.type == SDL_EVENT_DROP_FILE  || event.type == SDL_EVENT_DROP_COMPLETE)
	{
		// The drop position comes in window points, like the mouse; the UI works
		// in drawable pixels. Same conversion updateUIInput does, and for the
		// same reason: on a Retina display the two differ by a factor of two.
		SDL_Window* win = window() ? window()->GetNativeWindow() : nullptr;
		int ww = 1, wh = 1, pw = 1, ph = 1;
		if (win) { SDL_GetWindowSize(win, &ww, &wh); SDL_GetWindowSizeInPixels(win, &pw, &ph); }
		const float dsx = ww > 0 ? static_cast<float>(pw) / ww : 1.0f;
		const float dsy = wh > 0 ? static_cast<float>(ph) / wh : 1.0f;
		if (event.type != SDL_EVENT_DROP_COMPLETE)
		{
			m_dropX = event.drop.x * dsx;
			m_dropY = event.drop.y * dsy;
		}
		switch (event.type)
		{
		case SDL_EVENT_DROP_BEGIN:
			m_dropPaths.clear();
			break;
		case SDL_EVENT_DROP_POSITION:
			m_widgets.dropHover(static_cast<float>(pw), static_cast<float>(ph),
			                    m_dropX, m_dropY, true);
			break;
		case SDL_EVENT_DROP_FILE:
			if (event.drop.data) m_dropPaths.emplace_back(event.drop.data);
			break;
		default:   // SDL_EVENT_DROP_COMPLETE
			// Dragging a file onto the window IS choosing it, exactly as picking
			// it in an open dialog is — same person, same intent, and the app was
			// handed the path either way. So the drop grants it, or the event
			// would arrive carrying a path the script is not allowed to read,
			// which is a file drop that cannot open a file. The grant belongs
			// HERE and not in the widget layer: turning a human gesture into a
			// permission is the host's job, and the dialogs do it from the same
			// side (HE::impl::fs::grantPath).
			for (const std::string& p : m_dropPaths) HE::impl::fs::grantPath(p);
			m_widgets.processDrop(static_cast<float>(pw), static_cast<float>(ph),
			                      m_dropX, m_dropY, m_dropPaths);
			m_dropPaths.clear();
			break;
		}
		return true;
	}

	// A focused in-game text field owns the keyboard: route text + edit keys to
	// the widget and swallow them so they don't drive the camera/gameplay.
	// Not under game-only routing: there the UI receives nothing, and a field
	// that still held focus from before the switch would otherwise keep eating
	// the movement keys with no way for the player to take them back.
	// A focused selectable LABEL owns a much smaller grammar than a field: it
	// can be selected in and copied out of, and nothing else. Its own block
	// rather than a widening of the one below, so a paragraph cannot swallow
	// Return, Backspace or a letter the application bound to something.
	if (m_world && HE::impl::input::mode() != HE::impl::input::Mode::GameOnly &&
	    m_world->widgets().isSelectingText() && event.type == SDL_EVENT_KEY_DOWN)
	{
		WidgetManager& wm = m_world->widgets();
		using TE = WidgetManager::TextEdit;
		const bool shift = (event.key.mod & SDL_KMOD_SHIFT) != 0;
		const bool ctrl  = (event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;
		const bool alt   = (event.key.mod & SDL_KMOD_ALT) != 0;
		switch (event.key.key)
		{
		case SDLK_LEFT:
			wm.editFocusedText((ctrl || alt) ? TE::WordLeft : TE::Left, shift);  return true;
		case SDLK_RIGHT:
			wm.editFocusedText((ctrl || alt) ? TE::WordRight : TE::Right, shift); return true;
		case SDLK_HOME: wm.editFocusedText(TE::Home, shift); return true;
		case SDLK_END:  wm.editFocusedText(TE::End,  shift); return true;
		case SDLK_UP:   wm.editFocusedText(TE::Up,   shift); return true;
		case SDLK_DOWN: wm.editFocusedText(TE::Down, shift); return true;
		case SDLK_A: if (ctrl) { wm.editFocusedText(TE::SelectAll, false); return true; } break;
		case SDLK_C:
			if (ctrl)
			{
				const std::string sel = wm.focusedSelection();
				if (!sel.empty()) SDL_SetClipboardText(sel.c_str());
				return true;
			}
			break;
		// Everything else belongs to whatever the application does with it. A
		// label is not a text box and must not act like one.
		default: break;
		}
	}
	if (m_world && HE::impl::input::mode() != HE::impl::input::Mode::GameOnly &&
	    m_world->widgets().isEditingText())
	{
		if (event.type == SDL_EVENT_TEXT_INPUT)
		{
			m_world->widgets().inputText(event.text.text);
			return true;
		}
		// What an input method is still building. Sent repeatedly while the user
		// types on a CJK keyboard, and finally as an empty string when the
		// composition is committed or cancelled — which is exactly what clears it.
		if (event.type == SDL_EVENT_TEXT_EDITING)
		{
			m_world->widgets().inputComposition(event.edit.text ? event.edit.text : "",
			                                    event.edit.start);
			return true;
		}
		if (event.type == SDL_EVENT_KEY_DOWN)
		{
			// The full editing grammar, not just "append and backspace": caret
			// keys, shift to select, and the clipboard (which SDL owns, hence
			// the copy in and out here rather than inside the widget layer).
			WidgetManager& wm = m_world->widgets();
			using TE = WidgetManager::TextEdit;
			const bool shift = (event.key.mod & SDL_KMOD_SHIFT) != 0;
			const bool ctrl  = (event.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_GUI)) != 0;
			const bool alt   = (event.key.mod & SDL_KMOD_ALT) != 0;
			switch (event.key.key)
			{
			// Word-wise variants first: Ctrl (Cmd on a Mac) and Alt both mean
			// "by word" for the arrows and Backspace, which is what the two
			// platform conventions expect and neither is wrong here.
			case SDLK_BACKSPACE:
				if (ctrl || alt) { wm.editFocusedText(TE::DeleteWordLeft, false); return true; }
				wm.inputBackspace(); return true;
			case SDLK_DELETE:    wm.editFocusedText(TE::Delete, false); return true;
			case SDLK_LEFT:
				wm.editFocusedText((ctrl || alt) ? TE::WordLeft : TE::Left, shift);
				return true;
			case SDLK_RIGHT:
				wm.editFocusedText((ctrl || alt) ? TE::WordRight : TE::Right, shift);
				return true;
			case SDLK_HOME:      wm.editFocusedText(TE::Home,  shift);  return true;
			case SDLK_END:       wm.editFocusedText(TE::End,   shift);  return true;
			// Only a multiline field answers these; in a single-line one they do
			// nothing and the key is still swallowed, because a focused text
			// field owns the arrow keys either way.
			case SDLK_UP:        wm.editFocusedText(TE::Up,    shift);  return true;
			case SDLK_DOWN:      wm.editFocusedText(TE::Down,  shift);  return true;
			case SDLK_RETURN:
			case SDLK_KP_ENTER:  wm.inputSubmit(); return true;
			case SDLK_A: if (ctrl) { wm.editFocusedText(TE::SelectAll, false); return true; } break;
			case SDLK_Z:
				// Ctrl+Z takes back, Ctrl+Shift+Z puts back — the chord every
				// platform agrees on. Ctrl+Y is the Windows spelling of redo and
				// is bound below for the people who reach for it.
				if (ctrl)
				{
					if (shift) wm.redoFocusedText(); else wm.undoFocusedText();
					return true;
				}
				break;
			case SDLK_Y: if (ctrl) { wm.redoFocusedText(); return true; } break;
			case SDLK_C:
				if (ctrl)
				{
					const std::string sel = wm.focusedSelection();
					if (!sel.empty()) SDL_SetClipboardText(sel.c_str());
					return true;
				}
				break;
			case SDLK_X:
				if (ctrl)
				{
					const std::string sel = wm.focusedSelection();
					if (!sel.empty()) { SDL_SetClipboardText(sel.c_str()); wm.deleteFocusedSelection(); }
					return true;
				}
				break;
			case SDLK_V:
				if (ctrl)
				{
					if (char* clip = SDL_GetClipboardText())
					{ wm.inputText(clip); SDL_free(clip); }
					return true;
				}
				break;
			default: break;
			}
			// ── A menu's shortcut, from inside a field somebody is typing in ──
			// After the switch above and not before it, and that is the whole
			// decision: an application that binds Ctrl+C to Edit → Copy must not
			// take the field's own copy away, because there is nothing left to
			// copy WITH — the clipboard lives out here and no graph can reach a
			// field's selection. So the field's chords win where they overlap,
			// and every other chord reaches the menu.
			//
			// Only WITH a modifier. A bare F5 while a form is being filled in is
			// a person typing, not a person reloading, and a menu that fired on
			// it would make text fields unusable in any application whose menus
			// carry plain-key shortcuts.
			if (!event.key.repeat && (ctrl || alt))
				if (menuShortcutFromKey(event.key)) return true;
			if (event.key.key != SDLK_ESCAPE) return true; // swallow other keys while typing
		}
	}

	if (event.type == SDL_EVENT_KEY_DOWN && !event.key.repeat)
	{
		// ── A menu's shortcut, nothing being typed ───────────────────────────
		// FIRST in this block and ahead of everything the widgets are polled
		// for: a shortcut is the menu answered without opening it, and a bar
		// that only answers once its own strip has been clicked open is not a
		// shortcut at all. Bare keys are allowed here — F5 means F5 when nobody
		// is in a text field.
		if (menuShortcutFromKey(event.key)) return true;
#if HE_FEATURE_DEV_HOTKEYS
		if (m_devHotkeys)
		{
			// V: static VSync toggle — DEVELOPMENT BUILDS ONLY. A shipped game has no
			// settings menu yet, and a stray V must not silently flip the player's
			// present mode; m_devHotkeys is true only for non-Release configurations
			// (HE_Game/CMakeLists.txt) or an export profile that asked for it.
			if (event.key.key == SDLK_V)
			{
				m_vsyncOn = !m_vsyncOn;
				setVSync(m_vsyncOn);
				HE_LOG_INFO(Core, "%s",
					m_vsyncOn ? "GameApplication: VSync ON" : "GameApplication: VSync OFF");
				return true;
			}
			// F10: the stats card — frame counters plus where the GPU's time goes. Same
			// rule as V: a development build only, and not swallowed while a text field
			// has the keyboard (that case returned above).
			if (event.key.key == SDLK_F10)
			{
				const bool on = m_devStats.toggle(m_widgets, contentManager());
				HE_LOG_INFO(Core, "%s",
					on ? "GameApplication: stats card ON"
					   : m_devStats.visible() || m_devStats.widgetId() != 0
					         ? "GameApplication: stats card OFF"
					         : "GameApplication: stats card could not be created (see the DevStatsTile line above)");
				return true;
			}
		}
#endif
		// Esc closes the topmost dialog, popup or menu FIRST, and only when
		// there is none does it mean what it always meant here. The order is the
		// whole point: a pause dialog that Escape cannot dismiss because Escape
		// is already spoken for is a dialog nobody can leave.
		if (event.key.key == SDLK_ESCAPE)
		{
			// Leaving a field comes first, and before closing anything: Escape
			// out of a search box means "stop typing", not "throw away the
			// dialog I was typing in". The focus stays where it is, so the very
			// next Tab carries on through the form.
			if (m_world && m_world->widgets().stopEditingText()) return true;
			if (m_world && m_world->widgets().closeTopLayer()) return true;
			// …and in an APPLICATION it means nothing else. There is no
			// FPS-style grab to give back — an app never took the cursor — so
			// toggling one here only hid the pointer of a program that has no
			// use for a hidden pointer. Not swallowed either: Escape is a key an
			// application's own logic is entitled to see.
			if (m_appMode) return false;
			setMouseCaptured(!m_mouseCaptured);
			return true;
		}
	}
	return false;
}

bool GameApplication::WantsPresent()
{
	// Outside application mode this is never consulted (the loop only asks in
	// event-driven mode), but answering true keeps the contract honest if that
	// ever changes: a game's world moves every frame whether the UI did or not.
	if (!m_appMode || !m_world) return true;
	// Consuming, once per frame — see WidgetManager::consumeVisualDirty for why
	// asking must also clear.
	return m_world->widgets().consumeVisualDirty();
}

bool GameApplication::StillComing()
{
	// DLSS that starts beside the first frames comes in with a swapchain made again (up to
	// 0.2 s) and another look: that belongs behind the loading picture, not into the player's
	// first second. A game that draws without it has nothing to wait for, nor has any app.
	const IRenderer* const r = renderer();
	return r && !m_appMode && HE::impl::settings::aaMethodFor(m_projectSettings.graphics.antiAliasing) == static_cast<int>(HE::AAMethod::DLSS)
	    && r->GetCapabilities().dlssStarting;
}

void GameApplication::OnRender(float deltaTime)
{
	// The base Application tolerates a null renderer ("running without graphics"),
	// so every renderer touch below goes through this one handle and its null check
	// — the checks used to be applied to some calls and forgotten on others.
	IRenderer* const r = renderer();

	// The stats card (F10): a bool test while hidden. Before the frame's UI is
	// extracted, so the text it shows is the one drawn this frame.
#if HE_FEATURE_DEV_HOTKEYS
	// HE_GAME_STATS=1: the card is up from the first frame, for a run nobody presses F10 in
	// (a remote reproduction, a scripted capture); HE_GAME_STATS_LOG adds its text to the log.
	if (m_devHotkeys && !m_devStatsEnvChecked)
	{
		m_devStatsEnvChecked = true;
		if (const char* v = std::getenv("HE_GAME_STATS"); v && *v && std::atoi(v) != 0 && !m_devStats.visible())
		{
			const bool on = m_devStats.toggle(m_widgets, contentManager());
			HE_LOG_INFO(Core, "GameApplication: stats card %s by HE_GAME_STATS", on ? "ON" : "could not be created");
		}
	}
	if (m_devHotkeys && m_devStats.visible())
	{
		static const char* const kBackendNames[] = { "OpenGL", "Vulkan", "D3D11", "D3D12", "Metal", "Software" };
		const std::size_t b = static_cast<std::size_t>(m_backend);
		int pw = 0, ph = 0;
		if (SDL_Window* w = window() ? window()->GetNativeWindow() : nullptr)
			SDL_GetWindowSizeInPixels(w, &pw, &ph);
		m_devStats.update(m_widgets, r, deltaTime,
		                  b < std::size(kBackendNames) ? kBackendNames[b] : "", pw, ph);
	}
#endif

	// ── "Open with", delivered once ──────────────────────────────────────────
	// Through the SAME door a drop uses, and deliberately so: an application that
	// opens what it is handed wants ONE place to say so, and whether the document
	// arrived by double-click or by being dragged onto the window is the system's
	// business, not the author's. Position (-1, -1) is honest — nothing was
	// dropped anywhere, so no element takes it and it reaches the GameInstance.
	// (On macOS this list is empty: the system sends an open event, which SDL
	// turns into the drop path above.)
	if (m_launchFilesPending)
	{
		m_launchFilesPending = false;
		const std::vector<std::string>& files = launchArguments();
		if (!files.empty())
		{
			for (const std::string& p : files) HE::impl::fs::grantPath(p);
			int pw = 1, ph = 1;
			if (SDL_Window* w = window() ? window()->GetNativeWindow() : nullptr)
				SDL_GetWindowSizeInPixels(w, &pw, &ph);
			m_widgets.processDrop(static_cast<float>(pw), static_cast<float>(ph),
			                      -1.0f, -1.0f, files);
		}
	}

	// Tray clicks, collected inside SDL's pump and delivered here — outside it,
	// where firing a graph is what the frame is for. Same reason the launch
	// files above wait, and the ids go to the GameInstance because the tray
	// belongs to the application and not to any element.
	if (!g_trayClicks.empty())
	{
		std::vector<std::string> clicks;
		clicks.swap(g_trayClicks);
		for (const std::string& id : clicks)
			PlatformEvents::trayItem(id, &m_gameInstance.runtime(), m_scriptContext.get(), &m_scriptInstances);
	}

	// Answered HTTP requests, collected on the worker thread and delivered here
	// for the same reason the tray's clicks are: firing a graph belongs in the
	// frame. The receivers get the HttpRequest and ask it what came back.
	for (int ticket = 0; HE::impl::http::takeFinished(ticket);)
		NetEvents::dispatchHttp(ticket, &m_gameInstance.runtime(), m_world.get(),
		                        m_scriptContext.get(), &m_scriptInstances);

	// Watched files and the preferences' interval write (StorageEvents, shared
	// with the editor's play mode). An idle application still reaches this line
	// because the event-driven loop keeps a 100 ms heartbeat.
	// Nothing about a file arriving is an OS event for this window, so the frame
	// that would draw the reaction has to be asked for.
	if (StorageEvents::dispatch(deltaTime, &m_gameInstance.runtime(), m_world.get(),
	                            m_scriptContext.get(), &m_scriptInstances) > 0)
		requestRedraw();
	if (PlatformEvents::language(m_gameInstance, m_scriptContext.get(), &m_scriptInstances))
		requestRedraw();

	// Timers. Same shape as the two above, and one thing more: the loop is
	// event-driven and wakes on a 100 ms heartbeat, so a timer left to that
	// would be up to a tenth of a second late on EVERY tick. The next due time
	// is handed to the loop as a shorter wait — asked again every frame,
	// because askWakeWithinMs is a one-shot.
	{
		// ONE dispatch for both frontends (the GameInstance's OnTimer and the
		// Lua/Python onTimer), shared with the editor's play mode — see
		// TimerSystem for why the two used to disagree.
		const int fired = TimerSystem::dispatch(deltaTime, &m_gameInstance.runtime(),
		                                        m_scriptContext.get(), &m_scriptInstances);
		// A timer coming due is not an OS event for this window, so the frame
		// that draws the reaction has to be asked for.
		if (fired > 0) requestRedraw();
		const double due = HE::impl::timer::nextDueSeconds();
		if (due >= 0.0)
		{
			// Rounded DOWN and never below one: waking a millisecond early costs
			// one idle turn of the loop, waking late is the thing this exists to
			// prevent.
			const double ms = due * 1000.0;
			askWakeWithinMs(ms < 1.0 ? 1 : static_cast<int>(ms));
		}
	}

	// Anti-cheat reports (docs/anti-cheat-plan.md §5.6): the events fire HERE,
	// at the frame's start beside the timers, so a handler's Respond To Report
	// lands before the frame ends — the responses run at the very end of this
	// function (m_antiCheat.flush), never here. Inert until a session attaches a
	// service and a replication; then a report is what wakes the frame that
	// draws the reaction.
	if (m_antiCheat.pump() > 0) requestRedraw();

#ifdef __APPLE__
	// ── The same menu bar, in the system bar (plan A6) ───────────────────────
	// Whether there IS one is asked here and not at startup: it is SDL's answer,
	// and it only becomes true once SDL has registered the application. Asking
	// once too early would draw the strip for the rest of the run.
	if (g_menuDirty)
	{
		g_menuDirty = false;
		m_widgets.setMenuBarNative(HE::AppMacMenu::available());
		HE::AppMacMenu::set(m_widgets.menuBar());
	}
	// A menu click comes out of AppKit's own run loop, so it waits exactly like a
	// tray click and arrives at the same door as the drawn bar's: OnMenuItem at
	// the GameInstance, carrying the id.
	{
		std::string menuItemId;
		while (HE::AppMacMenu::take(menuItemId))
			PlatformEvents::menuItem(menuItemId, &m_gameInstance.runtime(), m_scriptContext.get(), &m_scriptInstances);
	}
#endif

	// The FocusLost pause. Not in a session: the others play on, and a host that
	// Alt+Tabs to send its join code would stop the world for all of them. Asked
	// every frame because a session can also end with the window in the background.
	if (m_focusLost && m_pauseOnFocusLoss && !m_netSession.isActive())
		HE::impl::time::pause(HE::impl::time::PauseReason::FocusLost);
	else
		HE::impl::time::resume(HE::impl::time::PauseReason::FocusLost);

	// Feed the per-frame engine clock + input snapshot so time.*/input.* nodes and
	// scripts read fresh values this frame (before the ECS/script updates below).
	HE::impl::time::advance(deltaTime);
	HE::impl::input::pushSdlSnapshot(input().mouse().dx, input().mouse().dy,
	                                glm::vec2(input().mouse().wheelX, input().mouse().wheel));
	// A click that landed on a UI element belongs to the UI alone. Swallowing it
	// at the widget call site would not be enough — scripts poll the buttons
	// straight out of this snapshot — so they are masked out of the snapshot
	// itself, which is the one place every frontend reads them from. Movement is
	// deliberately left alone: only the buttons are the UI's.
	const auto inputMode = HE::impl::input::mode();
	// Under the loading picture nobody plays yet (see m_inputCovered): the polled
	// state goes the same way as under UI-only, the events are dropped before OnEvent.
	if (loadingScreenUp()) m_inputCovered = true;
	// The hardware's buttons, not SDL's: a release that went to a window which is gone
	// would leave SDL's pressed, and the game deaf.
	else if (m_inputCovered && SDL_GetGlobalMouseState(nullptr, nullptr) == 0) m_inputCovered = false;
	if (inputMode == HE::impl::input::Mode::UIOnly || m_inputCovered)
	{
		// UI-only is the stronger form of the masking below: not "the click
		// landed on a button" but "gameplay is not being played right now".
		// Keys, buttons and the wheel go; the POSITION stays, because a widget
		// graph asking where the pointer is deserves the truth and a position on
		// its own moves nothing.
		HE::impl::input::setKeysDown({});
		HE::impl::input::setMouse(HE::impl::input::mousePosition(), glm::vec2(0.0f), 0u, glm::vec2(0.0f));
	}
	else if (m_uiWantsPointer)
		HE::impl::input::setMouse(HE::impl::input::mousePosition(),
		                         HE::impl::input::mouseDelta(), 0u,
		                         HE::impl::input::scrollDelta());
	// Gamepad snapshot: PUSHED from Input's merged frame, deadzone-filtered —
	// the snapshot never polls SDL itself (one owner per device stream).
	// Reported as disconnected under UI-only: the pad is the menu's now, and a
	// gameplay graph polling it must see the same nothing the keyboard shows.
	if (inputMode == HE::impl::input::Mode::UIOnly || m_inputCovered)
	{
		HE::impl::input::setGamepad(false, nullptr, 0, nullptr, 0);
	}
	else
	{
		float axes[SDL_GAMEPAD_AXIS_COUNT];
		for (int a = 0; a < SDL_GAMEPAD_AXIS_COUNT; ++a)
			axes[a] = input().gamepadAxisFiltered(static_cast<SDL_GamepadAxis>(a));
		HE::impl::input::setGamepad(input().gamepad().connected,
		                           axes, SDL_GAMEPAD_AXIS_COUNT,
		                           input().gamepad().buttons, SDL_GAMEPAD_BUTTON_COUNT);
	}
	// Pausing stops the pads (the explosion before the pause menu must not keep
	// shaking); requests made while paused still go through, for menu clicks.
	// UI-only does NOT close it — a menu is exactly where a click may be felt.
	HE::impl::input::setRumbleGate(true, HE::impl::time::isPaused());

	// From here on there are TWO clocks, and which one a tick gets is a design
	// decision, not a detail:
	//   gameDt — the scaled one (time.setTimeScale), for everything that IS the
	//            game: scripts, physics, cameras, animation, the ECS systems.
	//   deltaTime — the raw frame time, for what has to keep running while the
	//            game is paused at scale 0: the UI (a pause menu that froze
	//            could never unpause itself) and timed debug primitives (which
	//            would otherwise never expire).
	const float gameDt = HE::impl::time::deltaTime();

	// Automatic quality (project setting / the player's switch): the controller is fed the
	// RAW frame time, not gameDt — a game paused at time scale 0 or in slow motion still
	// renders frames, and those frames are what the target frame rate is about.
	// A window nobody can see is held to a low frame rate on purpose (Window.h, background
	// throttle): those frames say nothing about the machine, so they are not measured.
	const bool throttled = window() && window()->IsInBackground() && HE::backgroundFrameInterval() != 0;
	if (!throttled) HE::impl::settings::tickAutoQuality(deltaTime);

	// Deferred scene transitions requested by scripts/graphs last frame: executed
	// at the frame START so nothing downstream touches a half-swapped world.
	executeSceneRequests();

	// Timed debug primitives (debug.* nodes/scripts) → the renderer's line pass.
	{
		std::vector<DebugLine> dbg;
		HE::impl::debug::collect(deltaTime, dbg);
		if (r) r->SetDebugLines(dbg);
	}

	// Register assets that finished streaming since last frame (main-thread insert —
	// safe point for the SlotMaps, never during draw). Budgeted so a burst of
	// simultaneously-finished loads is spread across frames instead of freezing one;
	// the rest stay queued for the next frame. Cheap no-op once fully streamed in.
	// The budget is TIME, a quarter of a 60 Hz frame, and covers registration and
	// the material warmup together, taken in batches of 16 while time is left. A
	// fixed 16 per frame made a level of 4 000 small assets take 250 frames
	// however cheap each one was (Thema 153).
	{
		using Clock = std::chrono::steady_clock;
		// Behind the splash nobody sees a frame, so there is nothing to spread.
		constexpr size_t kStreamBatch    = 16;
		const double     kStreamBudgetMs = loadingScreenUp() ? 100.0 : 4.0;
		const Clock::time_point streamStart = Clock::now();
		double spentMs = 0.0;
		while (spentMs < kStreamBudgetMs)
		{
			const std::vector<HE::UUID> justRegistered =
				contentManager().pollAsyncResults(kStreamBatch, kStreamBudgetMs - spentMs);
			// Warm up node-graph material pipelines the moment their material becomes
			// resident — building the pipeline here (before the material is first drawn)
			// keeps the first frame that shows it from stalling on a synchronous
			// cross-compile inside the encoder loop. Non-material ids are skipped.
			if (!justRegistered.empty() && r)
				r->WarmupMaterials(justRegistered);
			if (justRegistered.size() < kStreamBatch) break;   // drained, or out of time
			spentMs = std::chrono::duration<double, std::milli>(Clock::now() - streamStart).count();
		}
	}

	// Per-frame ECS script update (Lua/Python onUpdate), before the systems tick so
	// script-driven transforms/params are reflected the same frame.
	updateScripts(gameDt);

	// A script often sets its level up in its first update. Behind the splash there is time to
	// have the workers read what it put on, instead of this frame's draw one by one. Once: a
	// game that holds the splash and adds something every frame loads beside its frames.
	if (loadingScreenUp() && !m_firstUpdateDone && m_world && !m_appMode)
	{
		m_firstUpdateDone = true;
		streamSceneAssets(*m_world, m_sceneStreamToken);
		awaitStreaming(0.25);
	}

	// Physics at a FIXED rate, the same one the editor previews at — the
	// project's (ProjectPhysicsSettings::fixedDt, default PhysicsWorld::kFixedDt).
	// A game that simulates at a different rate than it was authored against is
	// not the same game.
	if (m_world && m_physicsWorld)
	{
		HE_PROFILE_SCOPE_N("PhysicsStep");
		// Bounded so a long stall (a streaming hitch, a breakpoint) cannot spiral
		// into ever more catch-up steps, with the bound riding the time scale —
		// the rule lives in HE::advanceFixedSteps so the editor's preview cannot
		// pace differently from the game it is previewing.
		HE::advanceFixedSteps(m_physicsAccum, gameDt, m_projectSettings.physics.fixedDt(),
		                      HE::impl::time::timeScale(),
		                      [&](float step){ m_physicsWorld->step(*m_world, step); });

		// ONE dispatch for both frontends: polling drains the queues, so a
		// second call would find nothing left and it would look like the
		// events simply never fire for that language.
		//
		// The world goes with it because a contact can name an entity that was
		// destroyed earlier in this very frame: entity.destroy from a script
		// touches no physics at all, so the body outlives the entity until the
		// next step reaps it. dispatch checks both ids against the registry and
		// drops the whole event — the guard is only as good as this argument.
		HE_PROFILE_SCOPE_N("CollisionDispatch");
		CollisionSystem::dispatch(*m_physicsWorld, *m_world,
		                          m_scriptContext.get(), m_scriptInstances,
		                          &m_gameInstance.runtime(), m_entityHost.instances());
	}

	// Cameras run AFTER physics, and after the scripts that move things: a camera
	// following a target it updated before the step would follow where that
	// target was LAST frame, and that lag is visible. Still before the systems
	// tick, so LOD and precipitation get this frame's camera position.
	// Not in an application: its camera is a still one that exists only so the
	// frame has a viewpoint, and a fly-camera controller there would answer WASD
	// while the user is typing into a text field.
	if (!m_appMode) updateCameraController(gameDt);
	// HE_GAME_CAMSWEEP=<degrees>: a witness pan — the scene camera yaws back and forth by that much (a 4 s period), so frame
	// generation and the upscalers are judged in motion without anyone at the controls (scripts/dlssg-witness).
	static const float s_camSweep = [] { const char* e = std::getenv("HE_GAME_CAMSWEEP"); return e ? float(std::atof(e)) : 0.0f; }();
	if (s_camSweep > 0.0f && m_world && !m_appMode)
		for (auto e : m_world->registry().view<TransformComponent, CameraComponent>())
		{
			// The base yaw and the clock belong to ONE camera: another camera entity takes its own yaw as the
			// new base (a world swap clears m_camSweep), or the sweep would swing around the old camera's heading.
			auto& tc = m_world->registry().get<TransformComponent>(e);
			if (m_camSweep.cam != e)
				m_camSweep = {e, tc.rotation.y, 0.0};
			m_camSweep.t += deltaTime;
			tc.rotation.y = m_camSweep.baseYaw + s_camSweep * float(std::sin(m_camSweep.t * 6.283185307 / 4.0));
			tc.dirty = true;
			break;
		}

	// Floating origin, when the project switched it on: once the camera is far
	// out, the world moves back under it (HE::shiftWorldOrigin). Here, after
	// physics and the camera and before anything else reads a position this
	// frame — never between two extracts of a frame (RenderExtractor::FrameScope).
	if (m_world && !m_appMode && m_projectSettings.physics.floatingOriginRadius > 0.0f)
	{
		for (auto e : m_world->registry().view<TransformComponent, CameraComponent>())
		{
			HE::updateFloatingOrigin(*m_world, m_physicsWorld.get(), HE::worldPositionOf(*m_world, e),
			                         m_projectSettings.physics.floatingOriginRadius);
			break;   // the camera the systems tick below follows, too
		}
	}
	// Then the cells of a split scene, against the camera where it now stands.
	if (m_world && !m_appMode) updateCellStreaming(gameDt);
	// The tile landscape of the scene, if it has one: tiles around the camera, before anything draws.
	if (m_world && !m_appMode) updateLandscape(gameDt);

	// Keep the audio listener + spatial sources tracking their entities.
	if (m_world && m_audioEngine.isInitialized())
		AudioSystem::updateSpatial(*m_world, m_audioEngine, m_physicsWorld.get());

	// Live widgets: per-frame logic tick (EventTick). RAW dt on purpose — the
	// pause menu is a widget, and a menu that stops ticking when the game pauses
	// cannot animate, count down, or hand the player a way back out.
	if (m_world)
	{
		// Widgets hanging at entities (WorldWidgetComponent) exist before their first tick.
		HE::syncWorldWidgets(*m_world, contentManager());
		m_world->widgets().tick(deltaTime);
		HE::updateWorldWidgetPlates(*m_world, contentManager(), renderer());   // their plates show what the tick left
	}

	// An animation is the one thing that changes the picture without anyone
	// touching the machine, and an event-driven application sleeps until
	// something happens (see Application::setEventDriven). Asking for the next
	// frame while one runs is what makes it run at the display's speed instead
	// of the idle heartbeat's ten frames a second. The last frame of an
	// animation still asks, and the one after it does not — the value has
	// arrived by then, so the loop goes back to sleep on its own.
	if (m_world && m_world->widgets().isAnimating()) requestRedraw();

	// Player instances: Tick + Input.<Action>.* events (mapping ticked against
	// the app Input state, which ProcessEvent keeps current).
	// The frame's MOVEMENT goes straight through to the input mapping: capture
	// only decides whether the OS keeps the cursor in the window, and an
	// uncaptured game still gets motion while the pointer is over it. The
	// BUTTONS are the exception — a mouse-button action binding is gameplay, so
	// it is masked while the pointer sits on a UI element, the same way the
	// editor blanks this very frame outside capture.
	// ── The session, BEFORE the simulation (plan §5.2) ───────────────────────
	// It drains the socket and runs its handlers: a client's incoming snapshot
	// and a host's incoming input are both INPUTS to this frame, so they belong
	// in front of everything that reads world state. Inert and nearly free while
	// no session is open, which is every single-player frame ever run.
	// Real time: the others' clocks do not stop with ours. On gameDt a pause or
	// slow motion here held back the snapshots and the calls-per-second window,
	// so a host in a pause refused every client's calls after two seconds' worth.
	m_netSession.setWorld(m_world.get());
	m_netSession.update(deltaTime);

	MouseFrame playerMouse = input().mouse();
	// …except while a rebind listens: a settings menu is UI-only by nature and
	// the pointer is on it, yet "click the mouse button you want" has to reach
	// the capture. Harmless for gameplay — the host silences every action while
	// it listens, and the UI hears no button meanwhile (updateUIInput).
	if ((m_uiWantsPointer || inputMode == HE::impl::input::Mode::UIOnly) &&
	    !HE::impl::input::isRebinding())
		playerMouse.buttons = 0;
	// A cutscene with Lock Player Input silences gameplay input like a pause.
	// So does the loading picture.
	m_playerHost.tick(input(), gameDt, playerMouse,
	                  m_inputCovered || (m_world && SequenceSystem::locksPlayerInput(m_world->registry())));
	// Entity classes: Tick, plus reaping the ones whose entity is gone — and
	// handing their bodies back as it notices them, rather than leaving them to
	// step()'s own sweep a frame later.
	m_entityHost.tick(gameDt);
	if (m_world) m_world->tickLevelScript(gameDt);

	// Every object's Fixed Tick, at the project's step, after the frame's Tick.
	{
		HE_PROFILE_SCOPE_N("FixedTick");
		HE::runFixedTicks(m_fixedTickAccum, gameDt, HE::impl::time::timeScale(),
		                  m_projectSettings.game.fixedTimestep, m_projectSettings.game.maxFixedSteps,
		                  &m_gameInstance.runtime(), m_scriptContext.get(), m_scriptInstances);
	}

	// Latent HorizonCode flow (Delay nodes): resume expired continuations on
	// the app-wide runtime (GameInstance + widgets + level + objects share it).
	// Both clocks: a Delay counts game seconds by default (so a pause stops it,
	// the rule Unreal/Unity timers follow), and real seconds when its Real Time
	// pin is set. Widgets share this runtime, so that pin is what lets a pause
	// menu time anything at all while the game behind it stands still.
	m_gameInstance.runtime().update(gameDt, deltaTime);

	// In-game UI pointer input (hover/click on buttons + scripted elements).
	updateUIInput();

	// Tick the shared gameplay/visual systems (weather, animation, particles, …) so a
	// shipped game animates exactly like the editor preview. Feed the active scene
	// camera's world position so LOD + precipitation follow the player.
	// An application has none of these in its (empty) world, and every one of them
	// would walk a view of zero entities per frame for the rest of its life.
	if (m_world && !m_appMode)
	{
		glm::vec3 camPos(0.0f);
		float camFovDeg = 60.0f;   // the RVT's native near view measures its radius against it
		for (auto e : m_world->registry().view<TransformComponent, CameraComponent>())
		{
			camFovDeg = m_world->registry().get<CameraComponent>(e).fovDegrees;
			// Composed from the parent chain, not read out of tc.worldMatrix: that
			// matrix is only as fresh as the last propagateTransforms. The rig path
			// above runs one, the free-flight path does not, and a camera spawned
			// this frame still carries the identity — which would put LOD and the
			// precipitation volume at the world origin instead of at the player.
			camPos = HE::worldPositionOf(*m_world, e);
			break;
		}
		const bool gpuParticles = GlobalState::getInstance().getCustomConfigBool("GpuParticles", true) &&
		                          r && r->GetCapabilities().supportsGpuParticles;
		// Unbraced on purpose: the scope reaches to the end of this block, which is
		// now the world-systems tick alone — the renderer pushes moved out from
		// under it when the app-mode branch turned out to be unreachable there.
		HE_PROFILE_SCOPE_N("SceneSystemsTick");
		// The VFX quality: the graphics the player's settings land in (host.applyQuality).
		ParticleSystem::setDensity(m_projectSettings.graphics.particleDensity);
		SceneSystems::tickWorld(*m_world, contentManager(), r, camPos, gameDt,
		                        m_physicsWorld.get(), gpuParticles);
		// The virtual texture of the landscape, after the terrain update of the tick: the exported config.json's switch on a
		// backend that can hold one, or HE_RVT=1 / 0 over it.
		const bool rvtOn = HE::landscape::RvtLandscape::wanted(
			GlobalState::getInstance().getCustomConfigBool("RuntimeVirtualTextures", false),
			r && r->GetCapabilities().supportsRvt);
		if (rvtOn != HE::matRvtEnabled())
		{
			HE::matSetRvtEnabled(rvtOn);
			contentManager().regenerateRvtMaterials();
		}
		if (r && rvtOn)
		{
			if (!m_rvtLandscape) m_rvtLandscape = std::make_shared<HE::landscape::RvtLandscape>(contentManager(), *r);
			m_rvtLandscape->setSettings(HE::landscape::RvtLandscape::settingsFromProject(m_projectSettings.rvt));
			m_rvtLandscape->setView(glm::radians(camFovDeg), static_cast<float>(m_windowHeight));
			m_rvtLandscape->tick(*m_world, camPos);
		}
		else if (m_rvtLandscape)
		{
			m_rvtLandscape->detach();
			m_rvtLandscape.reset();
		}
		// Animation last, after every system that could have moved something this
		// frame — a state machine reads what gameplay just produced. Still ahead
		// of extraction, which consumes the bone matrices.
		// A packaged build has no edit mode, so root motion is always applied here.
		HE::RootMotionContext rootMotion{ m_physicsWorld.get() };
		// Cutscenes, likewise always on here; an uninitialised audio engine
		// (no device) makes them play silent, not stop.
		HE::SequenceContext sequences{ &m_audioEngine, m_physicsWorld.get() };
		SceneSystems::tickAnimation(*m_world, contentManager(), gameDt, &m_animatorHost,
		                            &rootMotion, &m_animNotifies, &sequences);

		// Drained HERE and not at the collision drain up in the physics block:
		// that one runs in the frame BEFORE the animation phase, so every notify
		// would reach its handler a frame late. dispatch empties the queue.
		HE_PROFILE_SCOPE_N("AnimationNotifyDispatch");
		AnimationNotifySystem::dispatch(m_animNotifies, *m_world,
		                                m_scriptContext.get(), m_scriptInstances,
		                                &m_gameInstance.runtime(), m_entityHost.instances(),
		                                &m_animatorHost);
	}

	// The weather's sound: rain/wind/snow/storm beds that follow the live weather and
	// thunder after each lightning strike, with nothing for gameplay code to do. After
	// the tick above so a strike is heard the frame it happens; quiet while paused (the
	// weather itself stands still then).
	if (m_world && !m_appMode)
	{
		HE_PROFILE_SCOPE_N("WeatherAudio");
		WeatherAudio::Frame frame;
		frame.realDt  = deltaTime;
		frame.gameDt  = gameDt;
		frame.audible = !HE::impl::time::isPaused();
		WeatherAudio::update(m_weatherAudio, *m_world, m_audioEngine, contentManager(), frame);
	}

	// ── Renderer settings, in BOTH modes ─────────────────────────────────────
	// This used to sit INSIDE the `if (m_world && !m_appMode)` block above, which
	// made the `if (r && m_appMode)` branch below unreachable: a condition nested
	// inside its own negation. Nothing warned, nothing failed, and the effect was
	// that an application never turned any of this off — it kept the renderer's
	// defaults and drew a sky, clouds and a ground behind its interface, paying
	// for the whole chain over an empty world. Found by capturing a frame and
	// asking why the fix that was supposedly already there had changed nothing.
	{
		// Post-process + lighting settings: the values the editor's Preferences
		// wrote to config.json (read into m_projectSettings.graphics at start), so
		// a shipped game looks like the editor preview it was authored in.
		// Capability-gated where a backend can be unable to do it at all.
		const HE::ProjectGraphics& gfx = m_projectSettings.graphics;
		// ── An application draws quads, not a world ──────────────────────────
		// Everything below is a WORLD effect: bloom over emissive surfaces, ambient
		// occlusion between them, anti-aliasing of their edges, global illumination
		// bouncing off them, screen-space reflections in them. An app has none, and
		// leaving them on means paying for a full post-processing chain over an
		// empty scene every frame — which is exactly what made an exported app feel
		// slow next to a running editor, both of them on one GPU.
		//
		// Pushed as OFF rather than skipped: the renderer keeps whatever it was
		// last told, so saying nothing would leave its own defaults (bloom and SSAO
		// are on by default) running.
		if (r && m_appMode)
		{
			r->SetBloomSettings(IRenderer::BloomSettings{ false, 1.0f, 0.6f });
			r->SetSSAOSettings(IRenderer::SSAOSettings{ false, 0.5f, 1.0f, 0 });
			r->SetDepthOfFieldSettings(IRenderer::DepthOfFieldSettings{});
			r->SetMotionBlurSettings(IRenderer::MotionBlurSettings{});
			// GI and SSR default to disabled, so their default-constructed form IS
			// the "off" push.
			r->SetGISettings(IRenderer::GISettings{});
			r->SetSSRSettings(IRenderer::SSRSettings{});
			r->SetOcclusionCullingSettings(IRenderer::OcclusionCullingSettings{});
			IRenderer::AntiAliasingSettings aaOff;
			aaOff.method = static_cast<int>(HE::AAMethod::Off);
			r->SetAntiAliasingSettings(aaOff);
			r->SetFrameGeneration(1);
			// Forward: the deferred path builds a G-buffer and runs a fullscreen
			// lighting resolve, for surfaces that do not exist here.
			r->SetRenderPath(HE::RenderPath::Forward);
			// …and no SKY. Same trap as the effects above, and it was left open:
			// the environment is pushed in the OTHER branch only, so an
			// application never said anything about it and the renderer kept its
			// own default — which draws one. An atmosphere behind a settings
			// dialog is not a subtle bug, and it cost a sky pass per frame.
			r->SetEnvironmentSettings(IRenderer::EnvironmentSettings{ .skyEnabled = false });
			// …and no post chain on the swapchain path either (D3D: the viewport
			// frame plus a copy per frame, for nothing).
			r->SetSwapchainPostProcessing(false);
		}
		else if (r && m_world)
		{
			// The settings below only reach the screen through the post chain,
			// which D3D11, D3D12 and Vulkan have only in their viewport frame; this sends the game
			// through it (IRenderer::SetSwapchainPostProcessing). Every frame,
			// like everything here — the call only stores a flag.
			r->SetSwapchainPostProcessing(true);
			// Bloom + AO. The packaged game pushed neither for a long time, which
			// meant a shipped build ran on the renderer's built-in defaults no
			// matter what the project was set to.
			r->SetBloomSettings(IRenderer::BloomSettings{
				gfx.bloomEnabled,
				gfx.bloomThreshold,
				gfx.bloomIntensity});
			r->SetSSAOSettings(IRenderer::SSAOSettings{
				gfx.ssaoEnabled,
				gfx.ssaoRadius,
				gfx.ssaoIntensity,
				gfx.ssaoMethod});
			// Depth of field — the editor's Preferences values, carried over by the
			// export dialog. Off by default; a backend without the pass ignores it.
			r->SetDepthOfFieldSettings(IRenderer::DepthOfFieldSettings{
				gfx.dofEnabled,
				gfx.dofFocusDistance,
				gfx.dofFocusRange,
				gfx.dofAperture});
			// Motion blur — likewise the editor's Preferences values via the export
			// dialog. Camera motion only; off by default.
			r->SetMotionBlurSettings(IRenderer::MotionBlurSettings{
				gfx.motionBlurEnabled,
				gfx.motionBlurIntensity,
				gfx.motionBlurMax});
			// Directional shadows are the PROJECT's (Config/ProjectSettings.json
			// next to project.hcfg), not config.json's: the same cascades the
			// editor's viewport showed. Defaults = the historical constants.
			{
				const HE::ProjectShadowSettings& sh = m_projectSettings.shadows;
				IRenderer::ShadowSettings s;
				s.distance     = sh.distance;
				s.cascadeCount = sh.cascadeCount;
				s.resolution   = sh.resolution;
				s.splitLambda  = sh.splitLambda;
				s.slopeBias    = sh.slopeBias;
				s.minBias      = sh.minBias;
				r->SetShadowSettings(s);
			}

			// Global Illumination — GlobalIlluminationEnabled/GIIndirectIntensity/
			// GILightRadius/GIShadowQuality, capability-gated so non-Metal/non-raytracing builds no-op.
			const bool giEnabled = gfx.giEnabled &&
			                       r->GetCapabilities().supportsGlobalIllumination;
			IRenderer::GISettings gi{
				giEnabled,
				gfx.giIndirectIntensity,
				gfx.giLightRadius};
			gi.shadowRays = IRenderer::GISettings::shadowRaysForQuality(
				gfx.giShadowQuality);
			r->SetGISettings(gi);

			// SSR — same config.json keys the editor writes, capability-gated
			// (Metal deferred tile mode only in v1).
			const bool ssrEnabled =
				gfx.ssrEnabled &&
				r->GetCapabilities().supportsScreenSpaceReflections;
			IRenderer::SSRSettings ssr;
			ssr.enabled      = ssrEnabled;
			ssr.intensity    = gfx.ssrIntensity;
			ssr.maxRoughness = gfx.ssrMaxRoughness;
			ssr.quality      = gfx.ssrQuality;
			r->SetSSRSettings(ssr);

			// CPU occlusion culling — the editor's Preferences toggle, carried
			// over by the export dialog. No capability gate: a backend without it
			// ignores the call.
			r->SetOcclusionCullingSettings(IRenderer::OcclusionCullingSettings{
				gfx.occlusionCulling });

			// Ray-traced GI reflections — same config.json keys the editor
			// writes, capability-gated (Metal tile deferred + HW RT in v1).
			const bool giReflEnabled =
				gfx.giReflectionsEnabled &&
				r->GetCapabilities().supportsGIReflections;
			IRenderer::GIReflectionSettings gr;
			gr.enabled      = giReflEnabled;
			gr.intensity    = gfx.giReflIntensity;
			gr.maxRoughness = gfx.giReflMaxRoughness;
			gr.quality      = gfx.giReflQuality;
			gr.bounces      = gfx.giReflBounces;
			gr.blur         = gfx.giReflBlur;
			r->SetGIReflectionSettings(gr);

			// Anti-aliasing — same config.json keys the editor's Preferences write
			// ("AntiAliasing" = AAMethod int, plus sharpness/scale/specular-AA).
			// Not capability-gated here: the backend runs the shared
			// IRenderer::ResolveAAMethod fallback itself, so a config authored on a
			// Metal machine opens sanely in a D3D11 build of the same game.
			IRenderer::AntiAliasingSettings aa;
			// The live graphics (the project's, then the player's quality preset and values) with the player's
			// upscaler and its mode (Rendering.setActiveUpscaler …) over them.
			aa.method             = HE::impl::settings::aaMethodFor(gfx.antiAliasing);
			aa.sharpness          = gfx.aaSharpness;
			aa.renderScale        = HE::impl::settings::renderScaleFor(gfx.renderScale);
			aa.specularAA         = gfx.specularAA;
			aa.specularAAStrength = gfx.specularAAStrength;
			r->SetAntiAliasingSettings(aa);
			// The player's (Rendering.<Tech>.FrameGen.setMode); 1 = off. HE_GAME_FRAMEGEN=n forces it for a witness run.
			static const char* s_fgOverride = std::getenv("HE_GAME_FRAMEGEN");
			r->SetFrameGeneration(s_fgOverride && *s_fgOverride ? std::atoi(s_fgOverride) : HE::impl::settings::frameGeneration());
			// Rendering.DLSS.FrameGen.setDynamic (NVIDIA dynamic MFG); HE_GAME_FRAMEGEN_DYNAMIC=1 forces it for a witness run.
			static const bool s_fgDynamic = [] { const char* e = std::getenv("HE_GAME_FRAMEGEN_DYNAMIC"); return e && *e == '1'; }();
			r->SetFrameGenerationDynamic(s_fgDynamic || HE::impl::settings::frameGenerationDynamic());
			r->SetLowLatencyMode(HE::impl::settings::lowLatencyModeFor());   // Rendering.<Tech>.LowLatency.setMode (Reflex)

			// Asset-detail levels of the quality presets (texture / material).
			r->SetQualitySettings(IRenderer::QualitySettings{ gfx.textureQuality, gfx.materialQuality });

			// Render path — same config.json key the editor's Preferences combo
			// writes ("RenderPath": 0 = Forward, 1 = Deferred), capability-gated. An absent
			// key is the engine's default, Deferred (EditorConfig::RenderPath); a backend that
			// cannot do it stays forward.
			r->SetRenderPath(configuredRenderPath(*r));

			// Push the scene environment to the renderer. The base Application renders the
			// world but never pushes EnvironmentSettings (that lived only in the editor), so
			// without this the weather sky / clouds / fog / flash would not show in-game.
			// The Sky is a scene entity now — no Sky entity → skip the sky pass.
			// makeEnvironmentSettings also ADVANCES the day-night cycle by deltaTime, so
			// it must stay exactly this one call per frame.
			const Entity gEnvEntity = m_world->environmentEntity();
			auto* env = (gEnvEntity == entt::null)
				? nullptr : m_world->registry().try_get<EnvironmentComponent>(gEnvEntity);
			if (!env)
				r->SetEnvironmentSettings(IRenderer::EnvironmentSettings{ .skyEnabled = false });
			else
			{
				// Scaled: the day-night cycle is world state, so slow motion slows
				// the sun and a pause holds it in place.
				r->SetEnvironmentSettings(HE::makeEnvironmentSettings(*env, gameDt));
				// Mirror onto the built-in sun/moon LightComponents, so gameplay code
				// reading them sees the Sky's values and not a stale default.
				m_world->syncEnvironmentLights();
			}
			// The rings the water physics raised this frame (bodies going into or out of
			// the water), for the water material. After the physics steps above; no
			// physics world, no rings.
			HE::water::pushRipples(r, m_physicsWorld.get());
		}
	}

	// ── Frame end: what the session collected ────────────────────────────────
	// Joins, leaves, connects, the session opening and closing. Queued by
	// update() at the frame's start and delivered HERE, not from inside the
	// handler that noticed them — running a graph in the middle of draining a
	// socket is the thing NetEvents.h exists to avoid. Before the anti-cheat
	// flush below, so a handler reacting to a join still has the whole kick
	// window in front of it.
	dispatchNetEvents();

	// ── Frame end: Bind To (docs/bind-to-variable-binding-plan.md §3.4) ──────
	// Every bound variable whose source moved this frame takes the new value.
	// After every script of the frame (ticks, Delays, UI clicks, OnRep above),
	// so whatever was written in frame N is bound at the end of frame N, and
	// before anything is drawn, so a bound HUD shows it in this very image.
	// Also while the game is paused: a pause menu bound to the Game Instance
	// follows it like the widget tick does. An event-driven app would not draw
	// a written value until the next input — hence the redraw.
	if (m_gameInstance.runtime().exchangeState() > 0) requestRedraw();

	// ── Frame end: the anti-cheat's responses ────────────────────────────────
	// LAST in the frame, after every script had its turn: a kick decided at the
	// frame's start is executed here, so a handler had the whole frame to
	// overrule it (plan §5.3). Nothing above returns early, which is what makes
	// "the end of the frame" one line rather than a promise.
	m_antiCheat.flush();
}

void GameApplication::OnWindowClosing(HE::WindowHandle handle)
{
	// Everything that hung in it goes with it. Not hidden — destroyed: the
	// window is about to stop existing, and a widget that still names it would
	// be drawn by nothing and clicked by nobody. destroyWidget also lets go of
	// any grab it held, which is what keeps the OTHER window clickable.
	const int gone = m_widgets.destroyWidgetsOfWindow(handle.id);
	if (gone > 0)
		HE_LOG_INFO(Widget, "Window %u closed — %d widget(s) destroyed with it",
		            handle.id, gone);
	// The pointer cannot still be in a window that is gone.
	if (m_widgets.pointerWindow() == handle.id)
		m_widgets.processPointer(0u, 1.0f, 1.0f, 0.0f, 0.0f, false, false);
	// …and the graph is told, LAST: a handler that opens the next window must
	// land in a world where this one is already finished with.
	PlatformEvents::windowClosed(handle.id, &m_gameInstance.runtime(), m_scriptContext.get(), &m_scriptInstances);
}

// The player's settings (HE::impl::settings) reach this application through
// these hooks: the API sits in HE_Scene and cannot see Input, the window or
// this audio engine. Base values are the CONFIGURED ones, captured here once,
// so "never chosen" and resetToDefaults both land on what the export said.
// The project's; config.json's "DefaultLanguage" wins over it (a build for one market). "" = the system's.
std::string GameApplication::defaultLanguage() const
{
	const std::string own = GlobalState::getInstance().getCustomConfigString("DefaultLanguage");
	return own.empty() ? m_projectSettings.game.defaultLanguage : own;
}

void GameApplication::installPlayerSettings()
{
	// The window is already in the player's mode and resolution (GetConfig), so the
	// apply below finds nothing to change.
	m_playerWindowMode = m_startWindowMode;
	m_playerResolution = m_startResolution;

	HE::impl::settings::Host host;
	host.stickDeadzone = input().stickDeadzone;
	host.vsync         = m_vsyncOn;
	host.windowMode    = m_windowMode;
	host.applyStickDeadzone = [this](float dz) { input().stickDeadzone = dz; };
	// Both display hooks compare before they touch the window: install applies
	// every value once, and re-entering the mode the window is already in is a
	// visible flicker on some platforms for nothing.
	host.applyVSync = [this](bool on)
	{
		if (on == m_vsyncOn) return;
		m_vsyncOn = on;
		setVSync(on);
	};
	host.applyDisplay = [this](HE::WindowMode mode, const std::optional<HE::impl::settings::DisplayMode>& res)
	{
		if (mode == m_playerWindowMode && res == m_playerResolution) return;
		// The exclusive mode first: SDL uses it the moment the window goes fullscreen.
		if (window())
			window()->SetFullscreenMode(res ? res->width : 0, res ? res->height : 0, res ? res->refreshRate : 0.0f);
		m_playerWindowMode = mode;
		m_playerResolution = res;
		setWindowMode(mode);
	};
	host.displayModes = [this]
	{
		std::vector<HE::impl::settings::DisplayMode> out;
		if (window())
			for (const HE::Window::DisplayModeInfo& m : window()->GetFullscreenModes())
				out.push_back({ m.width, m.height, m.refreshRate });
		return out;
	};
	host.windowResolution = [this]
	{
		HE::impl::settings::DisplayMode m;
		if (SDL_Window* w = window() ? window()->GetNativeWindow() : nullptr)
		{
			SDL_GetWindowSizeInPixels(w, &m.width, &m.height);
			if (const SDL_DisplayMode* d = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(w))) m.refreshRate = d->refresh_rate;
		}
		return m;
	};
	// The player's layer only: the bus's fader (the project's value, a script's
	// fade) stays as it is and the two multiply.
	host.applyVolume = [this](const std::string& bus, std::optional<float> volume)
	{
		if (!m_audioEngine.isInitialized()) return;
		const float gain = volume.value_or(1.0f);
		if (bus == HE::impl::settings::kMaster) { m_audioEngine.setMasterPlayerGain(gain); return; }
		if (!m_audioEngine.hasBus(bus)) return;   // Settings::Audio refuses a bus the project does not have
		m_audioEngine.setBusPlayerGain(bus, gain);
	};
	host.buses = [this]
	{
		std::vector<std::string> out;
		for (const HE::AudioBusDef& d : m_config.audioBuses.buses) out.push_back(d.name);
		return out;
	};
	// Graphics quality: the base is the live struct as OnInit filled it from the
	// export's config (readGraphicsFromConfig), the project's shadows beside it.
	// The player's choice lands back in the same two members, which the per-frame
	// renderer push reads, so the next frame draws it.
	host.baseGraphics = m_projectSettings.graphics;
	host.baseShadows  = m_projectSettings.shadows;
	host.applyQuality = [this](const HE::ProjectGraphics& g, const HE::ProjectShadowSettings& s)
	{
		m_projectSettings.graphics = g;
		m_projectSettings.shadows  = s;
	};
	// Automatic quality: what the project starts with, and yes — this is the application
	// that may run it (an application build has no scene to scale).
	host.baseAuto             = m_projectSettings.autoQuality;
	host.autoQualityAvailable = !m_appMode;
	// No apply hook for the upscaler: the renderer-settings push in OnRender
	// reads the choice every frame (settings::aaMethodFor / renderScaleFor).
	host.upscaler    = HE::impl::settings::upscalerNameOf(GlobalState::getInstance().getCustomConfigInt("AntiAliasing", 1));
	host.renderScale = static_cast<float>(GlobalState::getInstance().getCustomConfigFloat("RenderScale", 1.0f));
	host.frameGeneration = std::clamp(GlobalState::getInstance().getCustomConfigInt("FrameGeneration", 1), 1, 6);
	host.frameGenerationDynamic = GlobalState::getInstance().getCustomConfigBool("FrameGenerationDynamic", false);
	host.language = defaultLanguage();
	host.graphicsSupport = [this]
	{
		HE::impl::settings::GraphicsSupport g;
		IRenderer* const r = renderer();
		if (!r || m_appMode) return g;   // an application draws no world to upscale
		const IRenderer::Capabilities c = r->GetCapabilities();
		g.fsr = c.supportsFSR; g.dlss = c.supportsDLSS; g.xess = c.supportsXeSS; g.metalFX = c.supportsMetalFX;
		g.renderScale        = c.supportsRenderScale;
		g.maxFrameGeneration = c.maxFrameGeneration;
		g.maxFrameGenerationDLSS = c.maxFrameGenerationDLSS;
		g.maxFrameGenerationXeSS = c.maxFrameGenerationXeSS;
		g.dynamicFrameGenerationDLSS = c.dynamicFrameGenerationDLSS;
		g.reflex = c.supportsReflex;
		g.antiLag = c.supportsAntiLag;
		g.xell = c.supportsXeLL;
		return g;
	};
	HE::impl::settings::install(std::move(host));
}

void GameApplication::OnShutdown()
{
	// The virtual texture driver hands its pool back to the renderer: while it still exists, not from the destructor.
	m_rvtLandscape.reset();
	// The session FIRST, and said out loud: leave() writes a goodbye and drops
	// every peer, so the others learn the seat is free now rather than waiting
	// out the transport timeout. A quitting host that simply vanished would
	// leave everybody staring at a frozen world for seconds. Whatever it queues
	// on the way out still reaches the scripts, whose runtime is intact here.
	m_netSession.leave();
	dispatchNetEvents();

	// Shut the gate (stops the pads) while the sink still points at a live
	// Input, then take the sink down — it captures `this`.
	HE::impl::input::setRumbleGate(false, false);
	HE::impl::input::setRumbleSink({});
	// Its hooks capture `this` as well.
	HE::impl::settings::uninstall();

	// The tray outlives the window unless it is taken down deliberately, and an
	// icon left in the menu bar of a program that has exited is the worst thing
	// a tray can do.
	destroyTray();
	g_trayClicks.clear();
	// The HTTP worker before anything it could still answer into. A request in
	// flight is waited out (up to its own timeout), which is why that timeout is
	// five seconds and not ten.
	HE::impl::http::shutdown();
	// The watches are this file's statics too, and one left standing would keep
	// stat-ing a path for an application that has stopped listening.
	HE::impl::fs::clearWatches();
	// …and so are the timers, for exactly the same reason.
	HE::impl::timer::cancelAll();
	// The streaming group must not ask a runtime that is about to go.
	HE::impl::streaming::install(nullptr);
	// The database connections last: closing one flushes it, and a file left
	// half-written is the one of these three that costs somebody their data.
	HE::impl::db::closeAll();
	// Preferences changed since the last interval write: quit is one of the three
	// moments Prefs writes (owner answer 80).
	HE::impl::prefs::flush();
#ifdef __APPLE__
	// Ours out of the system bar again, SDL's own left standing. One application
	// per process, and this file's statics outlive the object that filled them.
	HE::AppMacMenu::set({});
	g_menuDirty = false;
#endif

	// Nothing streams for a game that is closing. Without this the process waits
	// at exit for every queued load: the pool drains its queue before it stops.
	m_sceneStreamToken.cancel();
	m_pendingStreamToken.cancel();
	cancelZoneStreaming();

	// Stop audio first: sounds reference asset PCM the ContentManager owns.
	m_audioEngine.shutdown();

	// Level script "OnLevelUnloaded" runs while the world is still alive (the
	// world's destructor is default and never calls clear(), so fire it here).
	if (m_world) m_world->fireLevelUnloaded();

	// Player instances go down before the GameInstance (their Destruct may still
	// reference it), symmetric to being spawned after its OnInit.
	m_animatorHost.end();
	m_entityHost.end();
	m_playerHost.end();
	// The host borrows the physics world and end() deliberately does not clear
	// that (the apps set it before begin()), so it is dropped here — before the
	// world it points at goes away.
	m_entityHost.setPhysicsWorld(nullptr);
	m_landscape.setPhysics(nullptr);   // its ground lives in that world: give it back first
	m_landscapePhysics = nullptr;
	m_physicsWorld.reset();

	// GameInstance OnShutdown fires last (symmetric to OnInit firing first).
	m_gameInstance.fireShutdown();

	// Clear the app-level UI while the runtime it registered on is still alive
	// (fires each widget's Destruct). It's a member destroyed before m_gameInstance
	// anyway, but the destructor doesn't fire Destruct — do it explicitly.
#if HE_FEATURE_DEV_HOTKEYS
	m_devStats.shutdown(m_widgets);
#endif
	m_widgets.clear();

	// Tear down ECS scripts before the world (their finalizers may touch entities).
	// The host services go FIRST, and while the context that published them still
	// exists: the copy ScriptContext hands to the Python backend is process-wide
	// and outlives this object, and every lambda in it captures `this`. AFTER
	// fireShutdown above, though — a GameInstance's OnShutdown graph still runs,
	// and it would be the one place where Create Object worked and
	// entity.spawnClass did not.
	if (m_scriptContext) m_scriptContext->setHostServices({});
	g_host = {};
	// The sink captured `this` and names the script context; drop both before
	// either is gone. detach() also ends any session still attached.
	m_antiCheat.setEventSink({});
	m_antiCheat.detach();
	m_scriptContext.reset();
	m_scriptInstances.clear();

	m_gameInstance.runtime().onVariableChanged = nullptr;
	HE_LOG_INFO(Core, "%s", "GameApplication::OnShutdown");
}
