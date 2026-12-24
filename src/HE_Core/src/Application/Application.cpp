#include "Application/Application.h"
#include <cstdint>
#include "Window/Window.h"
#include "Diagnostics/Logger.h"
#include "Diagnostics/Profiler.h"
#include "Diagnostics/EngineProfiler.h"
#include "Diagnostics/StartupTimes.h"
#include "Diagnostics/HardwareInfo.h"    // the GPU and the display go to HE::setGpuInfo / setDisplayInfo (Thema 337)
#include "Platform/BuildProfile.h"   // HE_FEATURE_PROFILER_CAPTURE / _TEST_HOOKS
#include <SDL3/SDL.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {
const char* rhiName(HE::RendererBackend api)
{
	switch (api)
	{
		case HE::RendererBackend::OpenGL: return "OpenGL";
		case HE::RendererBackend::Metal:  return "Metal";
		case HE::RendererBackend::D3D11:  return "D3D11";
		case HE::RendererBackend::D3D12:  return "D3D12";
		case HE::RendererBackend::Vulkan: return "Vulkan";
		case HE::RendererBackend::Software: return "Software";
		default:                          return "unknown";
	}
}

// A modal box in a run nobody watches does not report the error, it hides it:
// the process sits on the dialog until whatever started it gives up, and a
// crash that should have been a red test with a log line becomes a timeout.
// The text is already in the log (the callers write it first), so hidden mode
// just skips the box.
void showErrorBox(const char* title, const char* text)
{
	if (HE::hiddenWindowRequested())
	{
		HE_LOG_WARN(Core, "Hidden mode: no message box for \"%s\"", title);
		return;
	}
	SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, title, text, nullptr);
}

// ── HE_PERF_INPUT_LATENCY_HZ: how old is the input when its frame commits ────
// HE_PERF_INPUT_EVENTS pushes its events right before the poll, so they are
// never old — it measures what handling costs, not how long an event waits.
// This one pushes from its own thread at N Hz, the way a real mouse delivers,
// so an event lands wherever the main thread happens to be — in the drawable
// wait, in the encode — and waits there like a real one. Per event it records
// arrival (SDL's push stamp) → dispatch in PollEvents → commit of the frame
// that consumed it (after Render/SwapBuffers; Render ends with the commit on
// Metal). Its own registered event type, swallowed in the event callback, so
// neither ImGui nor Input ever sees it. Off unless set; read once. Part of the
// perf automation, so dev builds only (HE_FEATURE_PROFILER_CAPTURE).
#if HE_FEATURE_PROFILER_CAPTURE
struct InputLatencyProbe
{
	int                   hz = 0;
	Uint32                type = 0;
	uint64_t              warmup = 300;   // same default as HE_PROFILE_WARMUP
	std::thread           pusher;
	std::atomic<bool>     running{ false };
	std::atomic<uint64_t> pushed{ 0 };
	// Main thread only.
	struct Polled { Uint64 stampNs, dispatchNs; };
	std::vector<Polled>   pending;
	std::vector<double>   toPoll, pollToCommit, toCommit;   // ms, per event
	uint64_t              frames = 0, firstFrame = 0;
	Uint64                windowStartNs = 0;
	uint64_t              pushedAtStart = 0;

	~InputLatencyProbe() { stop(); }

	void start(bool perFrameInjectorOn)
	{
		const char* v = std::getenv("HE_PERF_INPUT_LATENCY_HZ");
		hz = (v && *v) ? std::max(0, std::atoi(v)) : 0;
		if (hz <= 0) return;
		if (perFrameInjectorOn)
		{
			HE_LOG_WARN(Core, "%s", "HE_PERF_INPUT_LATENCY_HZ ignored: HE_PERF_INPUT_EVENTS is on too");
			hz = 0;
			return;
		}
		if (const char* w = std::getenv("HE_PROFILE_WARMUP")) warmup = std::strtoull(w, nullptr, 10);
		type = SDL_RegisterEvents(1);
		if (type == 0) { hz = 0; return; }
		HE_LOG_INFO(Core, "HE_PERF_INPUT_LATENCY_HZ=%d: pushing timestamped events from a "
		            "thread, measuring after frame %llu", hz, static_cast<unsigned long long>(warmup));
		running = true;
		pusher = std::thread([this]
		{
			const auto period = std::chrono::nanoseconds(1000000000ll / hz);
			auto next = std::chrono::steady_clock::now();
			while (running.load(std::memory_order_relaxed))
			{
				SDL_Event e{};
				e.type      = type;
				e.user.code = 0xB3;
				SDL_PushEvent(&e);   // stamps SDL_GetTicksNS() on the way in
				pushed.fetch_add(1, std::memory_order_relaxed);
				next += period;
				std::this_thread::sleep_until(next);
			}
		});
	}

	void stop()
	{
		running = false;
		if (pusher.joinable()) pusher.join();
	}

	// From the event callback. True = one of ours, swallow it.
	bool take(const SDL_Event& e)
	{
		if (hz <= 0 || e.type != type) return false;
		pending.push_back({ e.common.timestamp, SDL_GetTicksNS() });
		return true;
	}

	// Right after the frame's commit.
	void committed(uint64_t frameIndex)
	{
		if (hz <= 0) return;
		const Uint64 now = SDL_GetTicksNS();
		if (frameIndex > warmup)
		{
			if (frames == 0)
			{
				firstFrame    = frameIndex;
				windowStartNs = now;
				pushedAtStart = pushed.load(std::memory_order_relaxed);
			}
			++frames;
			for (const Polled& p : pending)
			{
				toPoll.push_back((p.dispatchNs - p.stampNs) * 1e-6);
				pollToCommit.push_back((now - p.dispatchNs) * 1e-6);
				toCommit.push_back((now - p.stampNs) * 1e-6);
			}
			if (frames % 600 == 0) report("so far");
		}
		pending.clear();
	}

	// `v` must be sorted ascending: report() sorts each series once for all its percentiles.
	static double pct(const std::vector<double>& v, double p)
	{
		if (v.empty()) return 0.0;
		return v[std::min(v.size() - 1, static_cast<size_t>(p / 100.0 * (v.size() - 1) + 0.5))];
	}

	static std::vector<double> sorted(std::vector<double> v)
	{
		std::sort(v.begin(), v.end());
		return v;
	}

	void report(const char* when)
	{
		if (hz <= 0 || frames == 0) return;
		const double secs = (SDL_GetTicksNS() - windowStartNs) * 1e-9;
		const double rate = secs > 0.0
			? (pushed.load(std::memory_order_relaxed) - pushedAtStart) / secs : 0.0;
		const std::vector<double> commit = sorted(toCommit), poll = sorted(toPoll),
		                          pollCommit = sorted(pollToCommit);
		HE_LOG_INFO(Core, "HE_PERF_INPUT_LATENCY (%s): %zu events over %llu frames (from frame %llu, "
		            "pushed %.0f Hz) | event->commit p50 %.2f p90 %.2f p99 %.2f ms | "
		            "event->poll p50 %.2f p90 %.2f | poll->commit p50 %.2f p90 %.2f",
		            when, toCommit.size(), static_cast<unsigned long long>(frames),
		            static_cast<unsigned long long>(firstFrame), rate,
		            pct(commit, 50), pct(commit, 90), pct(commit, 99),
		            pct(poll, 50), pct(poll, 90),
		            pct(pollCommit, 50), pct(pollCommit, 90));
	}
};
InputLatencyProbe g_inputLatency;
#endif
} // namespace

namespace HE
{
	Application::Application(std::string startupPath)
	{
		m_globalState = &GlobalState::getInstance();
		// Named before the first record so every main-thread line is attributable;
		// worker threads name themselves in JobSystem.
		HE::Log::setThreadName("Main");
		m_globalState->setLogFile(startupPath);
		{
			// The banner is the first thing in the file: without it a log is just a
			// stream of messages with no idea which build, OS or machine produced it.
			char* argv0[1] = { const_cast<char*>(startupPath.c_str()) };
			HE::Log::logStartupBanner("HorizonEngine", 1, argv0);
		}
		m_globalState->readConfig();
		// parent_path(), not string concatenation: startupPath is argv[0], the
		// EXECUTABLE, so appending "Content" produced ".../HorizonEditor.exeContent"
		// — a directory that cannot exist. It went unnoticed because the editor
		// replaces this root the moment a project loads, so only the window
		// between construction and that load ever saw it; the log line printed
		// the nonsense every run and nobody read it. GameApplication has always
		// built the same path correctly.
		const std::string contentPath =
			(std::filesystem::path(startupPath).parent_path() / "Content").string();
		m_contentManager.setContentRoot(contentPath);
		HE_LOG_INFO(Core, "Content root: %s", contentPath.c_str());
	}
	Application::~Application()
	{
		HE_LOG_INFO(Core, "%s", "Application destructor called");
		m_globalState->writeConfig();
		HE_LOG_INFO(Core, "%s", "Application shutdown complete");
		HE::Log::logShutdownSummary();
		HE::Log::closeLogFile();
	}

	bool Application::splashTakesEvent(const SDL_Event& e)
	{
		if (m_splashWindowId && e.type >= SDL_EVENT_WINDOW_FIRST && e.type <= SDL_EVENT_WINDOW_LAST &&
		    e.window.windowID == m_splashWindowId)
		{
			// The splash's own window comings and goings mean nothing to the application:
			// its focus loss would pause a game that is only just starting. Asked by the
			// remembered id, because the last of them, the focus going to the application's
			// window, is polled when the splash is already gone. Except that somebody who
			// closes it means the program behind it.
			if (e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) m_window->RequestClose();
			return true;
		}
		if (!m_splash.isOpen()) return false;
		switch (e.type)
		{
		// Pressed at the loading picture, so meant for nobody. Files that were dropped
		// or opened with the program are not in this list: those are for it.
		case SDL_EVENT_KEY_DOWN:          case SDL_EVENT_KEY_UP:
		case SDL_EVENT_TEXT_INPUT:        case SDL_EVENT_TEXT_EDITING:
		case SDL_EVENT_MOUSE_MOTION:      case SDL_EVENT_MOUSE_WHEEL:
		case SDL_EVENT_MOUSE_BUTTON_DOWN: case SDL_EVENT_MOUSE_BUTTON_UP:
		case SDL_EVENT_FINGER_DOWN:       case SDL_EVENT_FINGER_UP: case SDL_EVENT_FINGER_MOTION:
			return true;
		default: return false;
		}
	}

	void Application::splashStatus(const std::string& text, float progress, float until)
	{
		StartupTimes::instance().step(text, msSinceProcessStart());
		m_splash.setStatus(text, progress, until);
	}

	void Application::logStartupTimes(const char* until)
	{
		const std::vector<std::string> rows = StartupTimes::instance().rows(msSinceProcessStart());
		HE_LOG_INFO(Core, "[startup] times until %s: ms since the process started, ms taken", until);
		for (const std::string& row : rows) HE_LOG_INFO(Core, "[startup] %s", row.c_str());
	}

	void Application::holdLoadingScreen(bool hold)
	{
		if (!m_splash.isOpen() || hold == m_splashLife.held()) return;   // a script may say it every frame
		m_splashLife.hold(hold);
		HE_LOG_INFO(Core, "[startup] splash %s by the game, %.0f ms since process start",
		            hold ? "held" : "released", msSinceProcessStart());
	}

	void Application::stepSplash(bool presented, double frameSeconds)
	{
		if (!m_splash.isOpen()) return;
		const double now = static_cast<double>(SDL_GetTicksNS()) * 1e-9;
		if (presented)
		{
			// DLSS that starts beside the first frames comes in with a swapchain made again (0.2 s)
			// and another picture: that belongs behind this one, not into the player's first second.
			const bool coming = m_contentManager.asyncInFlightCount() > 0
			                 || (m_renderer && m_renderer->GetCapabilities().dlssStarting);
			m_splashLife.framePresented(now, frameSeconds, coming);
			if (m_splashRunOutAt < 0.0) m_splash.setStatus("Loading", -1.0f, 0.97f);
			m_splash.pulse();   // these frames build little that would move the bar
		}
		if (!m_splashLife.done(now)) { m_splash.repaintIfDue(); return; }
		if (m_splash.style() == SplashStyle::Fullscreen)
		{
			// The bar runs to its end, and is seen there for one frame, before the picture goes.
			constexpr double kRunOut = 0.15;   // seconds
			if (m_splashRunOutAt < 0.0) { m_splashRunOutAt = now; m_splashRunOutFrom = m_splash.progress(); }
			if (m_splash.progress() < 1.0f)
			{
				const float part = static_cast<float>(std::min(1.0, (now - m_splashRunOutAt) / kRunOut));
				m_splash.setStatus("Ready", part < 1.0f ? m_splashRunOutFrom + (1.0f - m_splashRunOutFrom) * part : 1.0f);
				return;
			}
		}
		m_splash.setStatus("Ready", 1.0f);
		closeSplash(m_splashLife.reason());
	}

	void Application::closeSplash(const char* why)
	{
		if (!m_splash.isOpen()) return;
		SDL_Window* const front = m_splash.window();
		SDL_Window* const back  = m_window ? m_window->GetNativeWindow() : nullptr;
		bool away = false;
		if (front && back && !(SDL_GetWindowFlags(back) & SDL_WINDOW_HIDDEN))
		{
			// The application's window takes the focus BEFORE the splash goes, or the
			// system hands it to some other program for a moment. Not when the player
			// has gone to another program meanwhile: that one keeps it.
			SDL_PumpEvents();
			away = !((SDL_GetWindowFlags(front) | SDL_GetWindowFlags(back)) & SDL_WINDOW_INPUT_FOCUS);
			if (!away)
			{
				// The player may be holding a mouse button down on the picture. SDL drops the
				// click that gives a window the focus, its release included, and would report
				// that button as pressed until the next click. This hint makes it take both.
				SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
				SDL_RaiseWindow(back);
				SDL_ResetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH);
			}
		}
		const bool wasGL = m_splash.usedGL();
		m_splash.close();
		HE_LOG_INFO(Core, "[startup] splash closed: %s, %.0f ms since process start%s",
		            why, msSinceProcessStart(), away ? ", another program has the focus" : "");
		// What was typed and clicked until now goes with it.
		SDL_ResetKeyboard();
		SDL_PumpEvents();
		SDL_FlushEvents(SDL_EVENT_KEY_DOWN, SDL_EVENT_TEXT_INPUT);
		SDL_FlushEvents(SDL_EVENT_MOUSE_MOTION, SDL_EVENT_MOUSE_WHEEL);
		SDL_FlushEvents(SDL_EVENT_FINGER_DOWN, SDL_EVENT_FINGER_MOTION);
		if (away)
		{
			// This window never had the focus, so nothing tells the application that it
			// is in the background. SDL reports the gain when the player comes back.
			SDL_Event e{};
			e.type            = SDL_EVENT_WINDOW_FOCUS_LOST;
			e.window.windowID = SDL_GetWindowID(back);
			SDL_PushEvent(&e);
		}
		// Destroying the splash's 2D renderer destroys whatever context it made
		// current, and on the OpenGL backend that can leave NO context bound —
		// the engine's next GL call would then go nowhere. Re-binding ours is
		// unconditional rather than gated on wasGL: on the platforms without a
		// native framebuffer the "software" renderer still reaches GL through
		// SDL's texture-framebuffer fallback, and it does not say so.
		if (m_window && m_window->GetGLContext())
		{
			SDL_GL_MakeCurrent(m_window->GetNativeWindow(),
			                   static_cast<SDL_GLContext>(m_window->GetGLContext()));
			if (wasGL)
				HE_LOG_INFO(Core, "%s", "Splash closed — GL context restored");
		}
	}

	namespace
	{
		// Hardware info (Thema 337): every connected display and the one the window is on, handed to
		// HE::setDisplays. Called when the renderer is up and again on every display event, so a window dragged to
		// another monitor, a monitor plugged in or taken out, or a resolution / scale change shows in the hardware
		// rows and the editor's Hardware page without a restart. The current display is the one the window overlaps
		// most (HE::displayForRect), with SDL's own answer as the fallback while no rectangle is known yet.
		void publishDisplays(SDL_Window* window)
		{
			static std::string lastCurrent;
			std::vector<HE::DisplayInfo> list;
			int n = 0;
			SDL_DisplayID* ids = SDL_GetDisplays(&n);
			const SDL_DisplayID primary = SDL_GetPrimaryDisplay();
			for (int i = 0; ids && i < n; ++i)
			{
				HE::DisplayInfo di;
				di.id = static_cast<int>(ids[i]);
				if (const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(ids[i]))
				{
					di.width = mode->w; di.height = mode->h; di.refreshHz = mode->refresh_rate;
				}
				di.scale = SDL_GetDisplayContentScale(ids[i]);
				if (const char* name = SDL_GetDisplayName(ids[i])) di.name = name;
				SDL_Rect bounds{};
				if (SDL_GetDisplayBounds(ids[i], &bounds)) { di.x = bounds.x; di.y = bounds.y; }
				di.primary = ids[i] == primary;
				list.push_back(std::move(di));
			}
			if (ids) SDL_free(ids);

			int current = -1;
			if (window)
			{
				int wx = 0, wy = 0, ww = 0, wh = 0;
				SDL_GetWindowPosition(window, &wx, &wy);
				SDL_GetWindowSize(window, &ww, &wh);
				// A display's bounds are in the same coordinates as the window, so the overlap is meaningful.
				if (ww > 0 && wh > 0) current = HE::displayForRect(list, wx, wy, ww, wh);
				if (current < 0)
				{
					const SDL_DisplayID did = SDL_GetDisplayForWindow(window);
					for (size_t i = 0; i < list.size(); ++i)
						if (static_cast<SDL_DisplayID>(list[i].id) == did) current = static_cast<int>(i);
				}
			}
			HE::setDisplays(list, current);
			const std::string now = current >= 0 ? HE::describeDisplay(list[static_cast<size_t>(current)]) : std::string{};
			if (now != lastCurrent)
			{
				if (!lastCurrent.empty() && !now.empty())
					HE_LOG_INFO(Core, "Hardware    : window is now on display %s (%d display(s) connected)", now.c_str(), static_cast<int>(list.size()));
				lastCurrent = now;
			}
		}
	}

	int Application::Run(int argc, char** argv)
	{
		if (argc > 1 && argv)
		{
			std::string cmd;
			for (int i = 1; i < argc; ++i)
			{
				const std::string a = argv[i] ? argv[i] : "";
				if (!cmd.empty()) cmd += ' ';
				cmd += a;
				// Kept, not just logged: this is where "open with" arrives on
				// Windows and Linux. Options are not documents, so anything
				// starting with a dash stays out of the list.
				if (!a.empty() && a[0] != '-') m_launchArgs.push_back(a);
				else if (!a.empty())           m_launchFlags.push_back(a);
			}
			HE_LOG_INFO(Core, "Command line: %s", cmd.c_str());
		}

		const ApplicationConfig cfg = GetConfig();
		HE_LOG_INFO(Core, "Configuration: backend=%s, window='%s' %ux%u mode=%d, vsync=%s",
		            rhiName(cfg.backend), cfg.windowprops.title.c_str(),
		            cfg.windowprops.width, cfg.windowprops.height,
		            static_cast<int>(cfg.windowprops.mode),
		            cfg.windowprops.vsync ? "on" : "off");

		// Startup timeline, every backend alike (Thema 196: D3D started far
		// slower than Metal/Vulkan). "[startup]" lines, one grep away in the log;
		// the D3D backends add their own phases under the same prefix.
		using StartupClock = std::chrono::steady_clock;
		const StartupClock::time_point startupT0 = StartupClock::now();
		auto startupMs = [](StartupClock::time_point t0) {
			return std::chrono::duration<double, std::milli>(StartupClock::now() - t0).count();
		};
		constexpr uint64_t kStartupFrameWatch  = 300;   // early frames that are watched
		constexpr double   kStartupSlowFrameMs = 250.0; // and logged when this slow
		bool firstPresentLogged = false;
		StartupTimes& startupTimes = StartupTimes::instance();
		startupTimes.start("Libraries, settings");
		startupTimes.step("Window system and window", msSinceProcessStart());

		// ── Hidden mode (see hiddenWindowRequested) ─────────────────────────
		// Before ANY SDL_Init(VIDEO), which the splash below may already do: on
		// macOS SDL registers the application right there, gives it a Dock icon
		// (activation policy Regular) and, once launching finishes, activates
		// it over whatever the person was typing into. A hidden window alone
		// stops none of that; this hint is the one thing SDL checks for both.
		// It does NOT remove the menu bar SDL builds — that is created outside
		// the hint's gate — it only stops the app from ever becoming active.
		// Hints need no SDL_Init and are plain strings elsewhere, so no #ifdef.
		if (hiddenWindowRequested())
		{
			SDL_SetHint(SDL_HINT_MAC_BACKGROUND_APP, "1");
			SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");
			SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_RAISED, "0");
		}

		WindowProps wp = cfg.windowprops;
		wp.api = cfg.backend;
		// The primary window first, but unseen: the splash takes its place, and only
		// a window that exists has one (the display scale, the clamp to the usable
		// screen and the window manager all have a say in it). Creating it costs
		// little; everything that takes a second comes after the splash.
		wp.startHidden = wp.startHidden || SplashScreen::wanted(cfg.splash);
		m_splash.preload(cfg.splash);
		m_window = std::make_unique<Window>(wp);
		m_window->SetEventCallback([this](const SDL_Event& e)
		{
			if (splashTakesEvent(e)) return;
#if HE_FEATURE_PROFILER_CAPTURE
			// HE_PERF_INPUT_LATENCY_HZ's own events stop here (no-op when off).
			if (g_inputLatency.take(e)) return;
			// F9 toggles a profiler benchmark capture, engine-wide (editor + game).
			// Dev builds only: in a release game F9 is the game's key.
			if (e.type == SDL_EVENT_KEY_DOWN && e.key.key == SDLK_F9 && !e.key.repeat)
			{
				toggleProfilerCapture();
				return;
			}
#endif
			// Hardware info: a display came, went or changed, or the window changed display.
			switch (e.type)
			{
			case SDL_EVENT_DISPLAY_ADDED:
			case SDL_EVENT_DISPLAY_REMOVED:
			case SDL_EVENT_DISPLAY_MOVED:
			case SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED:
			case SDL_EVENT_DISPLAY_DESKTOP_MODE_CHANGED:
			case SDL_EVENT_DISPLAY_CONTENT_SCALE_CHANGED:
			case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
			case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
				if (m_window) publishDisplays(m_window->GetNativeWindow());
				break;
			default: break;
			}
			// Forward window-close events for secondary windows
			if (e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
			{
				if (m_secondaryWindows.count(e.window.windowID))
				{
					// Through the same door destroyWindow uses, so the host is
					// told exactly once however the window came to close.
					destroyWindow(WindowHandle{ e.window.windowID });
					return;
				}
			}
			// Mouse MOVEMENT is accumulated unconditionally, ahead of the
			// consume gate below. It is raw device data, and deciding who may
			// act on it is the consumer's job — the game always, the editor only
			// while play mode holds the mouse. Running it through the gate would
			// make ImGui's "I want the mouse" the arbiter of whether a captured,
			// cursor-hidden play session gets to look around, which it is not.
			m_input.ProcessMouseEvent(e);
			// Gamepad hot-plug rides the same ungated path as mouse motion:
			// ImGui never competes for pads (NavEnableGamepad stays off), so
			// there is nothing a consume gate could arbitrate.
			m_input.ProcessGamepadEvent(e);
			// Give the derived application a chance to handle/consume the event first
			// (e.g. EditorApplication forwards it to ImGui).
			if (!OnEvent(e))
				m_input.ProcessEvent(e);
		});
		HE_LOG_INFO(Core, "%s", "Window created");

		// HiDPI diagnostic: logical points vs physical pixels. A ratio > 1 means
		// the high-pixel-density drawable is active (no blurry OS upscaling).
		if (SDL_Window* sw = m_window->GetNativeWindow())
		{
			int lw = 0, lh = 0, pw = 0, ph = 0;
			SDL_GetWindowSize(sw, &lw, &lh);
			SDL_GetWindowSizeInPixels(sw, &pw, &ph);
			HE_LOG_INFO(Core, "Window size: %dx%d logical, %dx%d pixels (HiDPI scale %.2f)",
				lw, lh, pw, ph, lw > 0 ? (float)pw / (float)lw : 1.0f);
		}

		switch (cfg.windowprops.mode)
		{
			case WindowMode::Fullscreen:
				// The exclusive mode first: SDL uses it the moment the window goes fullscreen.
				if (wp.fullscreenWidth > 0)
					m_window->SetFullscreenMode(wp.fullscreenWidth, wp.fullscreenHeight, wp.fullscreenRefreshRate);
				m_window->SetFullscreen(true);
				break;
			case WindowMode::Borderless: m_window->SetBorderless(true);  break;
			default: break;
		}

		// ── The splash ───────────────────────────────────────────────────────
		// Up before anything else can take a second: a renderer alone needs one to
		// four, and until now that time was spent staring at an empty window.
		const StartupClock::time_point splashT0 = StartupClock::now();
		startupTimes.step("Loading picture", msSinceProcessStart());
		m_splashLife = SplashLife(/*untilCalm=*/cfg.splash.style == SplashStyle::Fullscreen);
		if (m_splash.open(cfg.splash, m_window->GetNativeWindow()))
		{
			HE_LOG_INFO(Core, "[startup] splash presented: %.0f ms since process start (opened in %.1f ms)",
			            msSinceProcessStart(), startupMs(splashT0));
			if (m_splash.window()) m_splashWindowId = SDL_GetWindowID(m_splash.window());
			if (m_splash.style() == SplashStyle::Fullscreen)
			{
				// The game's window goes up at once, covered: it has its final size before
				// the renderer builds anything for it, and nothing has to appear later.
				// The panel does not cover it, so there it waits for the end of OnInit.
				m_window->ShowBehind(m_splash.window());
				m_splash.placeOver(m_window->GetNativeWindow());
				// The game decides about the cursor in its OnInit; over the picture it is
				// only in the way.
				if (m_splash.window()) SDL_HideCursor();
				wp.startHidden = false;
			}
		}
		else if (wp.startHidden && !cfg.windowprops.startHidden)
		{
			// It was to open and could not: then the window itself, as without one.
			m_window->Show();
			wp.startHidden = false;
		}
		startupTimes.step("Controllers", msSinceProcessStart());
		m_window->InitGamepads();

		startupTimes.step("Initialising renderer", msSinceProcessStart());
		// The bar's shares are the measured times of a start with DLSS (the table in
		// docs/game-loading-screen-2026-12-24.md): renderer, OnInit, first frame, the rest.
		m_splash.setStatus("Initialising renderer", 0.04f, 0.28f);
		HE_LOG_INFO(Core, "[startup] app phase=window+splash ms=%.1f", startupMs(startupT0));
		const StartupClock::time_point rendererT0 = StartupClock::now();
		// The GPU choice (Thema 337), read before the renderer exists: the backends that can pick an adapter
		// create their device on it. "" = the default adapter.
		{
			const std::string gpu = HE::loadPreferredGpu();
			HE::setPreferredGpuId(gpu);
			if (!gpu.empty()) HE_LOG_INFO(Core, "Hardware    : GPU choice from the settings: %s", gpu.c_str());
		}
		m_renderer = CreateRenderer();
		try
		{
			if (m_renderer)
			{
				m_renderer->SetContentManager(&m_contentManager);
				m_renderer->Initialize(m_window.get());
				// Window already set the GL swap interval at creation; apply the
				// configured VSync to the renderer too so Metal/Vulkan/D3D start in
				// the right present mode.
				m_renderer->SetVSync(cfg.windowprops.vsync);
				HE_LOG_INFO(Core, "%s", "Renderer initialized");
				// Hardware info (Thema 337): the renderer knows which GPU it runs on, the window system
				// which display the window is on. Scripts and the editor's Hardware page read both.
				HE::setGpuInfo(m_renderer->GetAdapterInfo());
				publishDisplays(m_window->GetNativeWindow());
				{   // One log line per group, so a bug report's log names the machine completely.
					const std::string summary = HE::hardwareSummary();
					size_t from = 0;
					while (from < summary.size())
					{
						size_t to = summary.find('\n', from);
						if (to == std::string::npos) to = summary.size();
						HE_LOG_INFO(Core, "Hardware    : %s", summary.substr(from, to - from).c_str());
						from = to + 1;
					}
				}
				HE_LOG_INFO(Core, "[startup] app phase=renderer backend=%s ms=%.1f",
				            rhiName(cfg.backend), startupMs(rendererT0));
			}
			else
			{
				HE_LOG_WARN(Core, "%s", "No renderer created — running without graphics");
			}
		}
		catch (const std::exception& e)
		{
			// Before the message box, not after: the splash is always-on-top and
			// would sit squarely over the one dialog that explains why there is
			// no editor. RAII would take it down too late.
			closeSplash("the renderer failed");
			HE_LOG_CRIT(Core, "%s", e.what());
			showErrorBox("Renderer Init Failed", e.what());
			return 1;
		}

		startupTimes.step("Starting up", msSinceProcessStart());
		m_splash.setStatus("Starting up", 0.28f, 0.55f);
		const StartupClock::time_point onInitT0 = StartupClock::now();
		m_running = true;   // before OnInit: a script may quit in its onBeginPlay
		OnInit();
		HE_LOG_INFO(Core, "[startup] app phase=OnInit ms=%.1f", startupMs(onInitT0));
		HE_LOG_INFO(Core, "%s", "OnInit complete — entering main loop");

		// The splash STAYS: the first frames build the pipelines and take as long
		// again as everything before them. stepSplash() takes it down.
		startupTimes.step("Frame 1", msSinceProcessStart());
		m_splash.setStatus("Drawing the first frame", 0.55f, 0.80f);
		// In hidden mode the window was created hidden regardless of startHidden
		// and Show() declines, so a hidden run stays hidden past this line.
		if (wp.startHidden) m_window->Show();
		// The witness for it: what SDL itself says about the window as the loop
		// starts. A locked screen or a CI runner has no window server to ask
		// "is anything on screen", so the run's own log has to answer.
		if (SDL_Window* sw = m_window->GetNativeWindow())
			HE_LOG_INFO(Core, "Primary window %s as the main loop starts",
			            (SDL_GetWindowFlags(sw) & SDL_WINDOW_HIDDEN) ? "hidden" : "shown");

		// App life cycle (iOS): an event watch, not the queue, because the OS
		// only waits for WILL_ENTER_BACKGROUND's handler, not for our next poll.
		// GPU work submitted after that point is refused, so the loop parks
		// until the app is in the foreground again.
		const SDL_EventFilter lifecycleWatch = [](void* self, SDL_Event* e) -> bool
		{
			Application& app = *static_cast<Application*>(self);
			switch (e->type)
			{
			case SDL_EVENT_WILL_ENTER_BACKGROUND:
				if (!app.m_suspended) { app.m_suspended = true; app.OnSuspend(true); }
				HE_LOG_INFO(Core, "%s", "App going to the background: ticking and drawing stop");
				break;
			case SDL_EVENT_DID_ENTER_FOREGROUND:
				if (app.m_suspended) { app.m_suspended = false; app.OnSuspend(false); }
				app.m_redrawRequested = true;   // an event-driven app has nothing else to redraw for
				HE_LOG_INFO(Core, "%s", "App back in the foreground");
				break;
			case SDL_EVENT_LOW_MEMORY:
				HE_LOG_WARN(Core, "%s", "The OS reports low memory: the app may be terminated");
				break;
			default: break;
			}
			return true;
		};
		SDL_AddEventWatch(lifecycleWatch, this);

		m_vsyncEnabled = cfg.windowprops.vsync;
		m_savedVsync   = m_vsyncEnabled;
		Uint64 lastTick = SDL_GetTicksNS();
		EngineProfiler& profiler = EngineProfiler::instance();

		// Last frame that was actually drawn — the reference the event-driven
		// heartbeat measures against (see setEventDriven).
		Uint64 lastDrawTick = SDL_GetTicksNS();
		// iOS shows nothing an app presents before its scene is on screen, and an
		// event-driven app presents again only on input: the first second always
		// presents, so an untouched app does not stay black.
		const Uint64 loopStartTick = lastDrawTick;

#if HE_FEATURE_PROFILER_CAPTURE
		{
			const char* perFrame = std::getenv("HE_PERF_INPUT_EVENTS");
			g_inputLatency.start(perFrame && std::atoi(perFrame) > 0);
		}
#endif

		while (m_running && !m_window->ShouldClose())
		{
			if (m_suspended)
			{
				// Parked in the background: only pump events until the
				// foreground event clears the flag, then restart the clock so
				// the first frame back does not carry the whole pause.
				Window::WaitForEvent(250);
				m_window->PollEvents();
				lastTick = lastDrawTick = SDL_GetTicksNS();
				continue;
			}
			// Event-driven idle: sleep inside SDL until something arrives instead
			// of spinning a full frame to discover that nothing did. The event is
			// left queued, so the PollEvents() below dispatches it as usual. A
			// pending redraw request skips the wait — it IS the something.
			// How long this turn may sleep, and how long the heartbeat is worth
			// for it. ONE number, read twice: sleeping 16 ms and then asking
			// whether 100 ms have passed would wake up and go straight back to
			// sleep, and the timer that asked for the short wait would never
			// get its frame.
			const int waitMs = (m_nextWakeMs >= 0 && m_nextWakeMs < m_idleHeartbeatMs)
			                 ? (m_nextWakeMs > 0 ? m_nextWakeMs : 1)
			                 : m_idleHeartbeatMs;
			// An open splash waits for presented frames, so it counts as starting too: a
			// first frame longer than that second would otherwise leave an idle app under it.
			const bool starting = m_splash.isOpen() || SDL_GetTicksNS() - loopStartTick < 1000000000ull;
			if (m_eventDriven && !m_redrawRequested && !starting)
			{
				HE_PROFILE_SCOPE_N("IdleWait");
				Window::WaitForEvent(waitMs);
			}

			const Uint64 nowTick = SDL_GetTicksNS();
			const Uint64 delta   = nowTick - lastTick;
			// Two numbers, on purpose. `measuredDt` is how long the last frame
			// actually took — that is what the hitch detector and the profiler are
			// asking about, and clamping it would hide exactly the stalls they
			// exist to report. `dt` is how far the world is advanced, capped at
			// kMaxFrameSeconds so a breakpoint or an alt-tab does not teleport
			// everything on the frame after it. See kMaxFrameSeconds.
			const float  measuredDt = delta > 0 ? static_cast<float>(delta) * 1e-9f
			                                    : (1.0f / 60.0f);
			const float  dt         = std::min(measuredDt, kMaxFrameSeconds);
			lastTick = nowTick;

			// Stamp every log record produced this frame with the frame index, so a
			// message can be lined up against a profiler capture or a video.
			HE::Log::setFrameNumber(++m_frameIndex);

			// ── HE_EXIT_AFTER_FRAMES: boot, draw, leave ─────────────────────
			// The one thing no unit test in this repository covers is STARTING:
			// the window, the renderer, the pak, the GameInstance's OnInit. A
			// null pointer there is a crash before anything a test can assert
			// on, and it stayed hidden until somebody launched the app by hand —
			// which is exactly how it was found, once.
			//
			// With this set, the application runs that many frames and then asks
			// to quit, so "does it boot" becomes an exit code a test can read.
			// It also turns hidden mode on (hiddenWindowRequested) — the run
			// is a script's, not a person's; HE_HIDDEN_WINDOW=0 shows it anyway.
			// Read once and cached: getenv per frame is a syscall for a value
			// that cannot change. A test hook: dev builds only.
#if HE_FEATURE_TEST_HOOKS
			{
				static const unsigned long long kExitAfter = []() -> unsigned long long
				{
					const char* v = std::getenv("HE_EXIT_AFTER_FRAMES");
					return (v && *v) ? std::strtoull(v, nullptr, 10) : 0ull;
				}();
				if (kExitAfter != 0 && m_frameIndex >= kExitAfter)
				{
					HE_LOG_INFO(Core, "HE_EXIT_AFTER_FRAMES=%llu reached — leaving cleanly",
					            kExitAfter);
					m_running = false;
				}
			}
#endif

			// ── HE_PROFILE_CAPTURE: a scripted F9 ───────────────────────────
			// The same benchmark capture F9 starts, but without a person at the
			// keyboard, so a measurement can be repeated byte-for-byte in its
			// setup: HE_PROFILE_WARMUP frames (default 300) to let pipelines,
			// streaming and temporal history settle, then HE_PROFILE_CAPTURE
			// frames recorded, dumped, and the application leaves
			// (HE_PROFILE_QUIT=0 keeps it running). HE_PROFILE_DETAILED=1 asks
			// for the serialized per-pass GPU capture; HE_PROFILE_COUNTERS=0
			// drops the per-encoder counter sampling of a normal capture, so an
			// FPS run is not perturbed by it (whole-frame GPU time only);
			// HE_PROFILE_VSYNC=keep
			// records at the vsync the app runs with instead of forcing it off
			// (the paced frame rate a user sees, not the headroom);
			// HE_PROFILE_NOTE labels the dump.
			//
			// This block and HE_CAPTURE_FRAME below are perf/image automation:
			// dev builds only (HE_FEATURE_PROFILER_CAPTURE).
#if HE_FEATURE_PROFILER_CAPTURE
			{
				struct AutoCapture
				{
					unsigned long long warmup = 300, frames = 0;
					bool detailed = false, counters = true, keepVsync = false, quit = true;
					std::string note;
				};
				static const AutoCapture kAuto = []
				{
					AutoCapture a;
					auto env = [](const char* k) -> const char* {
						const char* v = std::getenv(k);
						return (v && *v) ? v : nullptr;
					};
					if (const char* v = env("HE_PROFILE_CAPTURE"))  a.frames   = std::strtoull(v, nullptr, 10);
					if (const char* v = env("HE_PROFILE_WARMUP"))   a.warmup   = std::strtoull(v, nullptr, 10);
					if (const char* v = env("HE_PROFILE_DETAILED")) a.detailed = std::atoi(v) != 0;
					if (const char* v = env("HE_PROFILE_COUNTERS")) a.counters = std::atoi(v) != 0;
					if (const char* v = env("HE_PROFILE_VSYNC"))    a.keepVsync = std::string(v) == "keep";
					if (const char* v = env("HE_PROFILE_QUIT"))     a.quit     = std::atoi(v) != 0;
					if (const char* v = env("HE_PROFILE_NOTE"))     a.note     = v;
					if (a.warmup == 0) a.warmup = 1;
					return a;
				}();
				if (kAuto.frames != 0)
				{
					const unsigned long long startAt = kAuto.warmup;
					const unsigned long long stopAt  = kAuto.warmup + kAuto.frames;
					if (m_frameIndex == startAt)
					{
						// The refresh rate belongs in the dump: a vsync-on
						// capture is pinned to it and says nothing without it.
						std::string note = kAuto.note.empty() ? std::string("HE_PROFILE_CAPTURE")
						                                      : kAuto.note;
						if (SDL_Window* sw = m_window ? m_window->GetNativeWindow() : nullptr)
							if (const SDL_DisplayMode* dm =
							        SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(sw)))
								note += " | display " + std::to_string(dm->w) + "x" +
								        std::to_string(dm->h) + " @" +
								        std::to_string(dm->refresh_rate) + " Hz, density " +
								        std::to_string(dm->pixel_density);
						EngineProfiler::instance().setDetailedGpuCapture(kAuto.detailed);
						EngineProfiler::instance().setGpuCounterSampling(kAuto.counters);
						toggleProfilerCapture(!kAuto.keepVsync, note.c_str());
						HE_LOG_INFO(Core, "HE_PROFILE_CAPTURE: recording %llu frames (%s, %s) — %s",
						            kAuto.frames,
						            kAuto.detailed ? "detailed GPU"
						                           : (kAuto.counters ? "normal GPU" : "normal GPU, counters off"),
						            kAuto.keepVsync ? "vsync kept" : "vsync forced off",
						            note.c_str());
					}
					else if (m_frameIndex == stopAt && EngineProfiler::instance().isRecordingOrPending())
						toggleProfilerCapture();
					else if (kAuto.quit && m_frameIndex == stopAt + 2)
					{
						HE_LOG_INFO(Core, "%s", "HE_PROFILE_CAPTURE: capture dumped — leaving cleanly");
						m_running = false;
					}
				}
			}

			// ── HE_CAPTURE_FRAME / HE_CAPTURE_PATH: what it actually drew ────
			// The companion to the frame budget above. "Does it start" is an exit
			// code; "does it LOOK right" is not, and a shipped application has no
			// editor to take a screenshot from. One frame, written as a plain
			// PPM (three lines of code, no encoder to link) for a human or a
			// script to look at.
			//
			// The capture happens BEFORE this frame is drawn, so it holds the
			// frame before it — which is why the default is well past the first.
			{
				static const unsigned long long kCaptureAt = []() -> unsigned long long
				{
					const char* v = std::getenv("HE_CAPTURE_FRAME");
					return (v && *v) ? std::strtoull(v, nullptr, 10) : 0ull;
				}();
				// CaptureViewport reads the OFFSCREEN target — the one the editor
				// shows in its viewport pane. A game renders straight to the
				// window and never allocates it, so a capture run has to ask for
				// it, once, before the frame it wants.
				if (kCaptureAt != 0 && m_frameIndex == 1 && m_renderer && m_window)
					m_renderer->SetViewportSize(m_window->GetWidth(), m_window->GetHeight());
				if (kCaptureAt != 0 && m_frameIndex == kCaptureAt && m_renderer)
				{
					std::vector<uint8_t> rgba;
					uint32_t cw = 0, ch = 0;
					const char* path = std::getenv("HE_CAPTURE_PATH");
					const std::string out = (path && *path) ? path : "capture.ppm";
					if (m_renderer->CaptureViewport(rgba, cw, ch) && cw > 0 && ch > 0)
					{
						if (std::FILE* f = std::fopen(out.c_str(), "wb"))
						{
							std::fprintf(f, "P6\n%u %u\n255\n", cw, ch);
							for (std::size_t i = 0; i + 3 < rgba.size(); i += 4)
								std::fwrite(&rgba[i], 1, 3, f);
							std::fclose(f);
							HE_LOG_INFO(Core, "Captured frame %llu (%ux%u) to %s",
							            kCaptureAt, cw, ch, out.c_str());
						}
						else
							HE_LOG_ERROR(Core, "Could not write the capture to %s", out.c_str());
					}
					else
						HE_LOG_ERROR(Core, "%s", "The renderer produced no frame to capture");
				}
			}
#endif

			// Hitch detector. A frame this long is always worth knowing about — it is
			// usually a synchronous asset load, a shader compile or a GC-like stall in
			// a script. Throttled so a systematically slow scene logs once a second
			// instead of every frame.
			if (measuredDt > kHitchSeconds && m_frameIndex > kHitchWarmupFrames)
				HE_LOG_THROTTLE(Core, Warning, 1.0,
				                "Frame hitch: %.1f ms (frame %llu)", measuredDt * 1000.0f,
				                static_cast<unsigned long long>(m_frameIndex));

			// Applies any pending start/stop (from F9) on the frame boundary so a
			// frame is always recorded whole or not at all.
			profiler.beginFrame(static_cast<double>(measuredDt) * 1000.0);

			// Wait for a frame slot FIRST, then sample input. The swapchain wait
			// (Metal: [layer nextDrawable], 8–19 ms p50 in the input audit,
			// docs/perf-audit/step4-input-audit-2026-09-27.md) used to sit
			// between PollEvents and the commit, so every frame's input was that
			// much older before the GPU even started on it. Same wait, same FPS —
			// it just happens before the input is read now. Not for an unseen
			// window: a minimised or occluded layer hands out no drawable and
			// nextDrawable runs into its 1 s timeout — every turn, even the
			// event-driven ones that end up not presenting. There the old
			// order (wait inside Render, only when it draws) stays.
			if (m_renderer && !m_window->IsInBackground())
			{
				HE_PROFILE_SCOPE_N("WaitForFrame");
				m_renderer->WaitForFrame();
			}

			// ── HE_PERF_INPUT_EVENTS: synthetic mouse load (perf audit) ─────
			// Every scripted capture runs with nobody at the mouse, so it can only
			// say what event handling costs when there are no events. This pushes
			// N motion events per frame into the SDL queue right before the poll —
			// what a 1000 Hz mouse delivers at 60 FPS is ~16 — sweeping slowly
			// across the primary window so ImGui's hover state actually changes
			// and the frame pays for that too, not just for the dispatch. Only
			// ImGui and Input see the position: SDL's own mouse state is not
			// touched by a pushed event. Read once; off (0) unless set. Dev
			// builds only, like the rest of the perf automation.
#if HE_FEATURE_PROFILER_CAPTURE
			{
				static const int kSynthMotion = []
				{
					const char* v = std::getenv("HE_PERF_INPUT_EVENTS");
					return (v && *v) ? std::max(0, std::atoi(v)) : 0;
				}();
				SDL_Window* sw = m_window ? m_window->GetNativeWindow() : nullptr;
				if (kSynthMotion > 0 && sw)
				{
					int w = 0, h = 0;
					SDL_GetWindowSize(sw, &w, &h);
					// One row per 240 frames (~4 s at 60 FPS), 40 points apart —
					// slow enough to dwell on a widget, so tooltips and help
					// lookups get their chance.
					static float s_x = 0.0f, s_y = 20.0f;
					const float step = w > 0 ? static_cast<float>(w) / (240.0f * kSynthMotion) : 1.0f;
					static bool s_logged = false;
					if (!s_logged)
					{
						s_logged = true;
						// The ImGui backend replaces a pushed position with the real
						// cursor when the app has keyboard focus and no window is
						// hovered; the log has to say whether that could happen.
						HE_LOG_INFO(Core, "HE_PERF_INPUT_EVENTS=%d: pushing motion events, "
						            "keyboard focus %s", kSynthMotion,
						            SDL_GetKeyboardFocus() ? "held" : "none");
					}
					for (int i = 0; i < kSynthMotion; ++i)
					{
						s_x += step;
						if (s_x >= static_cast<float>(w))
						{
							s_x = 0.0f;
							s_y += 40.0f;
							if (s_y >= static_cast<float>(h)) s_y = 20.0f;
						}
						SDL_Event e{};
						e.type            = SDL_EVENT_MOUSE_MOTION;
						e.motion.windowID = SDL_GetWindowID(sw);
						e.motion.which    = 1;
						e.motion.x        = s_x;
						e.motion.y        = s_y;
						e.motion.xrel     = step;
						SDL_PushEvent(&e);
					}
				}
			}
#endif

			// ── HE_PERF_KEY_HOLD=<key name>: a held key (perf audit) ────────
			// The keyboard half of the synthetic load: from frame 50 on, the key
			// goes down once and then repeats every frame, the event stream a
			// held key delivers (macOS repeats at up to ~30 Hz). Only ImGui and
			// Input see it; SDL's own keyboard state is not touched by a pushed
			// event. Read once; off unless set. HE_PERF_KEY_RMB=1 first moves
			// the pointer to the window's centre (frame 45) and presses the right
			// button there (frame 49), so a W lands in the editor's fly-look the
			// way a hand on mouse and keyboard delivers it. Dev builds only, like
			// the rest of the perf automation — this is a synthetic input
			// injection hook and must not exist in a Shipping binary.
#if HE_FEATURE_PROFILER_CAPTURE
			{
				static const SDL_Scancode kHeldKey = []
				{
					const char* v = std::getenv("HE_PERF_KEY_HOLD");
					return (v && *v) ? SDL_GetScancodeFromName(v) : SDL_SCANCODE_UNKNOWN;
				}();
				static const bool kHoldRmb = []
				{
					const char* v = std::getenv("HE_PERF_KEY_RMB");
					return v && std::atoi(v) > 0;
				}();
				SDL_Window* sw = m_window ? m_window->GetNativeWindow() : nullptr;
				if (kHoldRmb && sw && (m_frameIndex == 45 || m_frameIndex == 49))
				{
					int w = 0, h = 0;
					SDL_GetWindowSize(sw, &w, &h);
					SDL_Event e{};
					if (m_frameIndex == 45)
					{
						e.type            = SDL_EVENT_MOUSE_MOTION;
						e.motion.windowID = SDL_GetWindowID(sw);
						e.motion.which    = 1;
						e.motion.x        = 0.5f * static_cast<float>(w);
						e.motion.y        = 0.45f * static_cast<float>(h);
					}
					else
					{
						e.type             = SDL_EVENT_MOUSE_BUTTON_DOWN;
						e.button.windowID  = SDL_GetWindowID(sw);
						e.button.which     = 1;
						e.button.button    = SDL_BUTTON_RIGHT;
						e.button.down      = true;
						e.button.clicks    = 1;
						e.button.x         = 0.5f * static_cast<float>(w);
						e.button.y         = 0.45f * static_cast<float>(h);
						HE_LOG_INFO(Core, "HE_PERF_KEY_RMB: right button down at %d,%d", w / 2, h * 45 / 100);
					}
					SDL_PushEvent(&e);
				}
				if (kHeldKey != SDL_SCANCODE_UNKNOWN && sw && m_frameIndex >= 50)
				{
					static bool s_down = false;
					SDL_Event e{};
					e.type         = SDL_EVENT_KEY_DOWN;
					e.key.windowID = SDL_GetWindowID(sw);
					e.key.scancode = kHeldKey;
					e.key.key      = SDL_GetKeyFromScancode(kHeldKey, SDL_KMOD_NONE, false);
					e.key.down     = true;
					e.key.repeat   = s_down;
					if (!s_down)
						HE_LOG_INFO(Core, "HE_PERF_KEY_HOLD: holding %s from frame %llu",
						            SDL_GetScancodeName(kHeldKey),
						            static_cast<unsigned long long>(m_frameIndex));
					s_down = true;
					SDL_PushEvent(&e);
				}
			}
#endif

			// A latency reducer's sleep (AMD Anti-Lag 2) belongs right before the input is read, so the frame starts
			// with the freshest input it can get. No-op without one.
			if (m_renderer) m_renderer->LatencyInputPoint();
			{
				HE_PROFILE_SCOPE_N("PollEvents");
				m_window->PollEvents();
			}
#if HE_FEATURE_PROFILER_CAPTURE
			// The positive control for HE_PERF_INPUT_EVENTS: a cost that does not
			// move with N only means something if the events were really handled.
			if (m_frameIndex == 100 && std::getenv("HE_PERF_INPUT_EVENTS"))
				HE_LOG_INFO(Core, "HE_PERF_INPUT_EVENTS: frame 100 dispatched %u events",
				            m_window->EventsLastPoll());
#endif
			if (m_window->ShouldClose()) break;

			// Snapshot pad state right after event polling so hot-plug from
			// this batch is reflected and every consumer in the frame sees the
			// same stick/button values.
			m_input.PollGamepads();

			// Does this frame get drawn at all? A game always draws. An
			// event-driven application draws when the OS gave it something, when
			// something asked for a redraw, or when the heartbeat expired — the
			// last one being the safety net under everything that changes the
			// screen without announcing it.
			const bool heartbeatDue =
				(nowTick - lastDrawTick) >= static_cast<Uint64>(waitMs) * 1000000ull;
			// Two decisions, not one. RUNNING a frame is cheap and has to happen
			// on the heartbeat regardless, or the clock stops: a script's Delay,
			// a timer, an animation all live in OnRender and would never fire.
			// PRESENTING it is the expensive half, and is settled after OnRender
			// by WantsPresent() — so a heartbeat that finds nothing changed ticks
			// the app forward without touching the GPU at all.
			const bool inputHappened = m_window->EventsLastPoll() > 0 || m_redrawRequested;
			const bool runThisFrame  = !m_eventDriven || inputHappened || heartbeatDue || starting;
			m_redrawRequested = false;
			if (!runThisFrame)
			{
				// Nothing happened. No OnRender, no Render, no swap — and the
				// input frame still has to end, or the next real frame would
				// read a stale mouse delta.
				m_input.EndFrame();
				HE_PROFILE_FRAME();
				// The short wake is deliberately NOT cleared here. Nothing ran,
				// so nobody had the chance to ask for it again, and clearing it
				// would drop the very frame it was asked for.
				continue;
			}
			// Consumed: OnRender is about to run and says again if it still
			// wants a short wait (see askWakeWithinMs).
			m_nextWakeMs = -1;

			// Settled inside the try (after OnRender) and read again by the swap
			// below, which sits outside it. True by default so a frame that threw
			// on its way through still ends cleanly the way it always did.
			bool present = true;
			try
				{
					// OnRender first: builds ImGui frame and calls ImGui::Render()
					// so GetDrawData() is valid when the renderer's overlay callback fires.
					{
						HE_PROFILE_SCOPE_N("OnRender");
						OnRender(dt);
					}
					// Now that the frame's logic has run, ask whether it is worth
					// showing. Always yes outside event-driven mode; inside it,
					// yes when input arrived and otherwise only when the app says
					// something changed. WantsPresent() is CONSUMING, so it is
					// called exactly once per frame and never inside a short-circuit.
					const bool appChanged = WantsPresent();
					present = !m_eventDriven || inputHappened || appChanged || starting;
					if (present) lastDrawTick = nowTick;
					if (m_renderer && present)
					{
						HE_PROFILE_SCOPE_N("Render");
						m_renderer->Render();
					}

					// Secondary windows, on the SAME decision as the primary.
					// In event-driven mode a frame that is not worth showing is
					// not worth showing in a tool window either, and redrawing
					// them anyway would keep a sleeping application busy — which
					// is the one thing event-driven drawing exists to avoid.
					if (present)
						for (auto& [id, win] : m_secondaryWindows)
						{
							if (m_renderer) m_renderer->RenderWindow(win.get());
							win->SwapBuffers();
						}
				}
			catch (const std::exception& e)
			{
				HE_LOG_ERROR(Core, "%s", e.what());
				closeSplash("a frame failed");   // it would cover the box
				showErrorBox("Render Error", e.what());
				m_running = false;
				break;
			}

			// The mouse movement belonged to the frame just drawn. Cleared here
			// rather than on read, so every reader in a frame sees the same
			// numbers instead of the first one draining it for the rest.
			m_input.EndFrame();

			// No swap for a frame that was only ticked: presenting an unchanged
			// image still costs a full buffer flip and, with VSync on, blocks
			// until the next refresh — which is exactly the cost this is here to
			// avoid.
			if (present)
			{
				HE_PROFILE_SCOPE_N("SwapBuffers");
				m_window->SwapBuffers();
				// The frame is committed (Metal/D3D/Vulkan inside Render, GL
				// in the swap): whatever input it polled is as old as it gets
				// on the CPU side.
#if HE_FEATURE_PROFILER_CAPTURE
				g_inputLatency.committed(m_frameIndex);
#endif
			}

			// Startup timeline, continued: when the first frame reached the
			// screen, and which of the early frames were slow. Busy time only
			// (from the end of the idle wait), so an event-driven sleep does not
			// read as a slow frame. Lazy work lands here — material warmup, a
			// project opened from the first frames.
			if (m_frameIndex <= kStartupFrameWatch)
			{
				const double busyMs = static_cast<double>(SDL_GetTicksNS() - nowTick) * 1e-6;
				if (present && !firstPresentLogged)
				{
					firstPresentLogged = true;
					HE_LOG_INFO(Core, "[startup] app first frame presented: frame=%llu ms=%.1f since Run, "
					                  "frameBusyMs=%.1f",
					            static_cast<unsigned long long>(m_frameIndex), startupMs(startupT0), busyMs);
					logStartupTimes("the first frame was presented");
				}
				else if (busyMs >= kStartupSlowFrameMs)
					HE_LOG_INFO(Core, "[startup] app slow frame=%llu busyMs=%.1f (%.1f since Run)",
					            static_cast<unsigned long long>(m_frameIndex), busyMs, startupMs(startupT0));
			}
			const double frameSeconds = static_cast<double>(SDL_GetTicksNS() - nowTick) * 1e-9;
			stepSplash(present, frameSeconds);

			// The start is over with the loading picture; without one, with the first quick frame.
			if (startupTimes.running() && firstPresentLogged)
			{
				constexpr uint64_t kOwnRows = 10;   // a picture that is held stands for thousands of frames
				const bool slow = frameSeconds * 1e3 >= kStartupSlowFrameMs && m_frameIndex < kStartupFrameWatch;
				if (!m_splash.isOpen() && !slow)
				{
					logStartupTimes("the start was over");
					startupTimes.stop();
					m_window->SetBlackUntilDrawn(false);
				}
				else if (m_frameIndex <= kOwnRows)
					startupTimes.step(m_frameIndex < kOwnRows ? "Frame " + std::to_string(m_frameIndex + 1)
					                                          : "Frames after that", msSinceProcessStart());
			}

			// Pull per-frame GPU timing + render counters from the backend while a
			// capture records (full per-pass) OR the editor's live HUD is open (cheap
			// whole-frame + counters). Zero overhead when neither is active.
			const bool profilerLive = profiler.liveEnabled();
			IRenderer::FrameGpuStats gs;
			bool gsPulled = false;
			if (m_renderer && (profiler.isRecording() || profilerLive))
			{
				gs       = m_renderer->GetFrameGpuStats();
				gsPulled = true;
				if (profiler.isRecording())
				{
					ProfRenderStats rs;
					rs.drawCalls      = gs.drawCalls;
					rs.triangles      = gs.triangles;
					rs.visibleObjects = gs.visibleObjects;
					rs.totalObjects   = gs.totalObjects;
					rs.vramUsedMB     = gs.vramUsedMB;
					rs.vramBudgetMB   = gs.vramBudgetMB;
					profiler.setRenderStats(rs);
					std::vector<ProfGpuPass> passes;
					passes.reserve(gs.passes.size());
					for (const auto& p : gs.passes) passes.push_back({ p.name, p.ms, p.approx });
					profiler.setGpuTimes(gs.gpuFrameMs, passes, gs.gpuTimingMode);
				}
			}

			profiler.endFrame();

			// Live overview sample (after endFrame so lastCpuFrameMs is this frame's).
			if (profilerLive)
			{
				ProfLiveFrame lf;
				lf.deltaMs    = static_cast<double>(measuredDt) * 1000.0;
				lf.cpuFrameMs = profiler.lastCpuFrameMs();
				if (gsPulled)
				{
					lf.gpuFrameMs = gs.gpuFrameMs;
					lf.draws      = gs.drawCalls;
					lf.triangles  = gs.triangles;
					lf.visible    = gs.visibleObjects;
					lf.total      = gs.totalObjects;
				}
				// Scene-side counters come from the world tick earlier in this
				// frame (SceneSystems::pushProfilerSceneCounters); the frame loop
				// cannot read them itself — HE_Core has no view of the registry.
				const ProfSceneCounters& sc = profiler.sceneCounters();
				lf.entities          = sc.entities;
				lf.lights            = sc.lights;
				lf.particles         = sc.particles;
				lf.streamingInFlight = sc.streamingInFlight;
				profiler.pushLive(lf);
			}

			// If a capture just stopped, a dump was written — log its path.
			std::string dumpPath;
			if (profiler.consumeJustDumped(dumpPath) && !dumpPath.empty())
				HE_LOG_INFO(Core, "%s",
				            ("Profiler dump written: " + dumpPath).c_str());

			HE_PROFILE_FRAME();

			// Optional frame-rate ceiling, applied ONLY when VSync is OFF and the user has
			// set a limit (m_maxFps > 0). Default is 0 = UNLIMITED, so the loop runs fully
			// uncapped (no added latency, full FPS) unless the user opts into a cap — e.g.
			// to smooth the editor's high-FPS mouse-look or cut idle GPU load. Skipped while
			// the profiler benchmarks (it wants a true uncapped capture).
			if (m_maxFps > 0.0f && !m_vsyncEnabled && !profiler.isRecording())
			{
				const Uint64 frameCapNs = static_cast<Uint64>(1.0e9 / m_maxFps);
				const Uint64 elapsed = SDL_GetTicksNS() - nowTick;
				if (elapsed < frameCapNs)
					SDL_DelayNS(frameCapNs - elapsed);
			}

			// Background throttle (see backgroundFrameInterval): nobody can see
			// any window of this application, so it runs at a low rate instead
			// of the 70+ FPS a hidden window gets. Independent of vsync — a
			// hidden window is not held to the display at all. SDL_DelayNS, not
			// WaitForEvent: that leaves the event queued and would return at
			// once on every later call. Restoring the window waits at most one
			// interval.
			{
				// Covered by its own loading picture is not "nobody can see it": it is loading.
				bool unseen = m_window->IsInBackground() && !m_splash.window();
				for (const auto& [id, win] : m_secondaryWindows)
					unseen = unseen && win->IsInBackground();
				const uint64_t interval = backgroundFrameInterval();
				const bool throttled = interval != 0 && unseen && !profiler.isRecording();
				if (throttled != m_backgroundThrottled)
				{
					m_backgroundThrottled = throttled;
					if (throttled)
						HE_LOG_INFO(Core, "Window in background — throttled to %.1f FPS",
						            1.0e9 / static_cast<double>(interval));
					else
						HE_LOG_INFO(Core, "%s", "Window back in view — full frame rate");
				}
				const uint64_t sleepNs = backgroundThrottleDelayNs(
					interval, unseen, profiler.isRecording(), SDL_GetTicksNS() - nowTick);
				if (sleepNs > 0)
				{
					HE_PROFILE_SCOPE_N("BackgroundThrottle");
					SDL_DelayNS(sleepNs);
				}
			}
		}

#if HE_FEATURE_PROFILER_CAPTURE
		// Before anything shuts SDL down under the pushing thread.
		g_inputLatency.stop();
		g_inputLatency.report("final");
#endif
		// Before anything takes its time shutting down, and before the primary window
		// goes, which would take the splash's window with it.
		closeSplash("the application ends");
		HE_LOG_INFO(Core, "%s", "Main loop exited — shutting down");
		SDL_RemoveEventWatch(lifecycleWatch, this);
		OnShutdown();
		// Detach and destroy secondary windows first — each through the same
		// door a user's click takes, so the host gets its OnWindowClosing for
		// every one of them and nothing is torn down behind its back. Ids
		// snapshotted: destroyWindow erases from the map it would iterate.
		{
			std::vector<uint32_t> ids;
			ids.reserve(m_secondaryWindows.size());
			for (const auto& [id, win] : m_secondaryWindows) ids.push_back(id);
			for (const uint32_t id : ids) destroyWindow(WindowHandle{ id });
		}
		m_secondaryWindows.clear();
		if (m_renderer)
			m_renderer->Shutdown();
		m_renderer.reset();
		m_window.reset();
		HE_LOG_INFO(Core, "%s", "Application shutdown complete");
		return 0;
	}

    void Application::Quit()
    {
        m_running = false;
    }

    HE::WindowHandle Application::createSecondaryWindow(const WindowProps& props)
    {
        if (!m_window)
        {
            HE_LOG_WARN(Core, "%s", "createSecondaryWindow called before Run() — ignoring");
            return {};
        }
        if (m_renderer && !m_renderer->GetCapabilities().supportsSecondaryWindows)
        {
            // Refused in ONE place rather than four backends each inventing an
            // excuse: GL clears the window black, Vulkan would redraw the whole
            // scene into it, D3D has no path at all. A window that opens onto
            // any of those is worse than one that does not open.
            HE_LOG_WARN(Core, "%s",
                "createSecondaryWindow: this renderer has no second-window path "
                "(Software and Metal do) — no window opened");
            return {};
        }
        WindowProps sp = props;
        // The graphics API is NOT the caller's to choose. The SDL flags follow
        // from it and cannot be changed afterwards, and one renderer draws into
        // both windows: a secondary created for the default (OpenGL) under a
        // software renderer has a GL flag and no SDL surface to blit into, which
        // fails inside the backend with nothing pointing back at here.
        sp.api = m_window->GetApi();
        auto win = std::make_unique<Window>(sp, /*isPrimary=*/false);
        uint32_t id = win->GetWindowId();
        if (m_renderer) m_renderer->AttachWindow(win.get());
        m_secondaryWindows[id] = std::move(win);
        HE_LOG_INFO(Core, "Secondary window created (id=%u)", id);
        return { id };
    }

    void Application::destroyWindow(WindowHandle handle)
    {
        auto it = m_secondaryWindows.find(handle.id);
        if (it == m_secondaryWindows.end()) return;
        // The host first, while the window is still there: it destroys the
        // widgets that hang in it and fires OnWindowClosed at the graph. A
        // handler that closes the window AGAIN would recurse, so the entry is
        // taken out of the map before the call and destroyed after it.
        auto win = std::move(it->second);
        m_secondaryWindows.erase(it);
        OnWindowClosing(handle);
        if (m_renderer) m_renderer->DetachWindow(win.get());
        win.reset();
        HE_LOG_INFO(Core, "Secondary window destroyed (id=%u)", handle.id);
    }

    Window* Application::getWindow(WindowHandle handle) const
    {
        auto it = m_secondaryWindows.find(handle.id);
        return it != m_secondaryWindows.end() ? it->second.get() : nullptr;
    }

    void Application::setWindowTitle(const std::string& title)
    {
        if (m_window) m_window->SetTitle(title);
    }

    void Application::setWindowSize(uint32_t width, uint32_t height)
    {
        if (m_window) m_window->SetSize(width, height);
    }

    void Application::setWindowMinimized()
    {
        if (m_window) m_window->Minimize();
    }

    void Application::setWindowMaximized(bool maximized)
    {
        if (!m_window) return;
        if (maximized) m_window->Maximize();
        else           m_window->Restore();
    }

    bool Application::windowMaximized() const
    {
        return m_window && m_window->IsMaximized();
    }

    void Application::setVSync(bool enabled)
    {
        m_vsyncEnabled = enabled;
        if (m_window)   m_window->SetVSync(enabled);
        if (m_renderer) m_renderer->SetVSync(enabled);
    }

#if HE_FEATURE_PROFILER_CAPTURE
    void Application::toggleProfilerCapture(bool forceVsyncOff, const char* note)
    {
        EngineProfiler& profiler = EngineProfiler::instance();
        if (profiler.isRecordingOrPending())
        {
            // Stop + dump on the next frame boundary; restore the pre-capture vsync.
            profiler.requestStop();
            setVSync(m_savedVsync);
            HE_LOG_INFO(Core, "%s", "Profiler: stop requested (F9)");
        }
        else
        {
            // Benchmark capture: run uncapped so frame times reflect true cost.
            m_savedVsync = m_vsyncEnabled;
            if (forceVsyncOff) setVSync(false);

            ProfSessionInfo info;
            info.backend = rhiName(m_globalState->getSelectedRHI());
#ifdef __APPLE__
            info.os = "macOS";
#elif defined(_WIN32)
            info.os = "Windows";
#else
            info.os = "Linux";
#endif
            if (SDL_Window* sw = m_window ? m_window->GetNativeWindow() : nullptr)
            {
                int pw = 0, ph = 0;
                SDL_GetWindowSizeInPixels(sw, &pw, &ph);
                info.width  = static_cast<uint32_t>(pw);
                info.height = static_cast<uint32_t>(ph);
            }
            info.vsync = m_vsyncEnabled;
            info.note  = (note && *note) ? note : "F9 benchmark capture";
            // Cap the capture so a forgotten F9 can't grow the buffer (and the JSON
            // dump) unbounded at 200+ fps — keep the newest N frames as a ring.
            constexpr size_t kMaxCaptureFrames = 20000; // ~100 s @ 200 fps
            profiler.requestStart(info, kMaxCaptureFrames);
            HE_LOG_INFO(Core, "Profiler: start requested (F9, vsync %s)",
                        m_vsyncEnabled ? "on" : "off");
        }
    }
#endif

    void Application::setWindowMode(WindowMode mode)
    {
        if (!m_window) return;
        switch (mode)
        {
            case WindowMode::Fullscreen:
                m_window->SetFullscreen(true);
                m_window->SetBorderless(false);
                break;
            case WindowMode::Borderless:
                m_window->SetFullscreen(false);
                m_window->SetBorderless(true);
                break;
            case WindowMode::Windowed:
                m_window->SetFullscreen(false);
                m_window->SetBorderless(false);
                break;
        }
    }
}
