#include "doctest.h"
#include "TestFsUtil.h"
#include <Application/Application.h>
#include <Diagnostics/GlobalState.h>
#include <Diagnostics/Log.h>
#include <SDL3/SDL.h>
#include <algorithm>
#include <filesystem>
#include <functional>
#include <stdexcept>
#include <vector>

// The loading picture inside a real Application::Run, start to finish, on SDL's
// dummy video driver: windows that exist and are on nobody's screen. Without a
// renderer, so a frame is quick and what is tested is the life of the splash: it
// is up during the first frames, holds when it is told to, swallows what was
// pressed at it, and is gone afterwards.
//
// With HE_HIDDEN_WINDOW the same runs go through the off-screen splash
// (HE_SPLASH_LOG_ONLY), which has no window to look for.

namespace fs = std::filesystem;

namespace
{
	class LoadingApp : public HE::Application
	{
	public:
		explicit LoadingApp(const std::string& path) : HE::Application(path) {}

		HE::SplashStyle                         style   = HE::SplashStyle::Fullscreen;
		HE::RendererBackend                     backend = HE::RendererBackend::Software;   // a plain window, no graphics API
		std::function<void(LoadingApp&)>        onInit;
		std::function<void(LoadingApp&, int)>   onFrame;     // the frame's number, from 1
		std::function<bool(LoadingApp&)>        stillComing;
		std::vector<bool>                       up;          // per frame: was the splash there?
		std::vector<SDL_Keycode>                keysHeard;
		int                                     otherWindows = 0;   // events of a window that is not the application's
		int                                     focusLost = 0;
		bool                                    eventDriven = false;

		using HE::Application::loadingScreenUp;
		using HE::Application::holdLoadingScreen;
		using HE::Application::setLoadingProgress;
		using HE::Application::window;

		void pressKey(SDL_Keycode key)
		{
			SDL_Event e{};
			e.type         = SDL_EVENT_KEY_DOWN;
			e.key.windowID = window()->GetWindowId();
			e.key.key      = key;
			e.key.down     = true;
			SDL_PushEvent(&e);
		}
		// The window that is not the application's. Null once it is gone.
		SDL_Window* splashWindow() const
		{
			SDL_Window* found = nullptr;
			int n = 0;
			if (SDL_Window** all = SDL_GetWindows(&n))
			{
				for (int i = 0; i < n; ++i)
					if (all[i] != window()->GetNativeWindow()) found = all[i];
				SDL_free(all);
			}
			return found;
		}

	protected:
		HE::ApplicationConfig GetConfig() const override
		{
			// SDL_Quit forgets its hints, so a second Run in one Stage would open real windows
			// on somebody's screen, in front of what they are doing.
			if (!SDL_GetHint(SDL_HINT_VIDEO_DRIVER)) throw std::logic_error("one Stage per run");
			HE::ApplicationConfig c;
			c.backend            = backend;
			c.windowprops.width  = 640;
			c.windowprops.height = 360;
			c.splash.enabled     = true;
			c.splash.style       = style;
			c.splash.title       = "Loading test";
			return c;
		}
		void OnInit() override
		{
			setEventDriven(eventDriven);
			if (onInit) onInit(*this);
		}
		bool WantsPresent() override { return !eventDriven; }   // an app in which nothing changes
		bool StillComing() override { return stillComing && stillComing(*this); }
		void OnRender(float) override
		{
			up.push_back(loadingScreenUp());
			if (onFrame) onFrame(*this, static_cast<int>(up.size()));
			if (up.size() >= 100) Quit();   // whatever a test forgot
		}
		bool OnEvent(const SDL_Event& e) override
		{
			if (e.type == SDL_EVENT_KEY_DOWN) keysHeard.push_back(e.key.key);
			if (e.type == SDL_EVENT_WINDOW_FOCUS_LOST) ++focusLost;
			if (e.type >= SDL_EVENT_WINDOW_FIRST && e.type <= SDL_EVENT_WINDOW_LAST &&
			    e.window.windowID != window()->GetWindowId())
				++otherWindows;
			return false;
		}
	};

	// The dummy driver, a config directory of its own, and everything put back.
	struct Stage
	{
		fs::path dir = fs::temp_directory_path() / "he_loading_run";
		bool     ok  = SDL_WasInit(SDL_INIT_VIDEO) == 0;
		explicit Stage(const char* videoDriver = "dummy")
		{
			fs::create_directories(dir);
			GlobalState::useShippedConfig(dir);
			SDL_SetHint(SDL_HINT_VIDEO_DRIVER, videoDriver);
			if (HE::hiddenWindowRequested())
				SDL_SetEnvironmentVariable(SDL_GetEnvironment(), "HE_SPLASH_LOG_ONLY", "1", true);
		}
		~Stage()
		{
			SDL_UnsetEnvironmentVariable(SDL_GetEnvironment(), "HE_SPLASH_LOG_ONLY");
			SDL_ResetHint(SDL_HINT_VIDEO_DRIVER);
			GlobalState::useShippedConfig({});
			GlobalState::getInstance().setConfigPersistent(true);
			he_test::removeAllQuiet(dir);
		}
		std::string exe() const { return (dir / "LoadingTest.exe").string(); }
	};
}

TEST_CASE("Loading picture: up until the application is on screen, and it hears nothing of what was pressed")
{
	Stage stage;
	REQUIRE(stage.ok);
	LoadingApp app(stage.exe());
	bool ownWindow = false, windowBehindShown = false, gone = false;
	int  focusLostUnderIt = -1, goneAt = 0;
	app.onFrame = [&](LoadingApp& a, int frame)
	{
		SDL_Delay(20);                        // the bar takes a moment to its end
		if (frame == 1)
		{
			ownWindow         = a.splashWindow() != nullptr;
			windowBehindShown = !(SDL_GetWindowFlags(a.window()->GetNativeWindow()) & SDL_WINDOW_HIDDEN);
		}
		if (a.loadingScreenUp())
		{
			focusLostUnderIt = a.focusLost;
			a.pressKey(SDLK_B);               // polled under the picture, and once in the queue when it goes
			if (SDL_Window* splash = a.splashWindow())
			{
				// What Windows does then: the picture loses the focus to the application, and
				// the event is polled when the picture is gone.
				SDL_Event e{};
				e.type            = SDL_EVENT_WINDOW_FOCUS_LOST;
				e.window.windowID = SDL_GetWindowID(splash);
				SDL_PushEvent(&e);
			}
		}
		else if (goneAt == 0)
		{
			goneAt = frame;
			gone   = a.splashWindow() == nullptr;
			a.pressKey(SDLK_C);
		}
		else if (frame == goneAt + 2) a.Quit();
	};
	CHECK(app.Run() == 0);
	// Two quick frames, 0.15 s for the end of the bar, one frame in which it is full.
	CHECK(goneAt >= 5);
	CHECK(goneAt <= 30);
	REQUIRE(app.up.size() == static_cast<size_t>(goneAt) + 2);
	for (int i = 0; i < goneAt - 1; ++i) CHECK(app.up[i]);
	CHECK(app.keysHeard == std::vector<SDL_Keycode>{ SDLK_C });
	CHECK(gone);
	if (!HE::hiddenWindowRequested())
	{
		CHECK(ownWindow);
		CHECK(windowBehindShown);       // before the first frame: drawn under the picture, not after it
		// The splash's own focus is not the application's: a game would open its pause
		// menu. The one loss that may be left at the end is the application's own window's:
		// this driver takes the focus from every window when one is destroyed.
		CHECK(focusLostUnderIt == 0);
		CHECK(app.focusLost <= 1);
	}
	CHECK(app.otherWindows == 0);
	CHECK(SDL_WasInit(SDL_INIT_VIDEO) == 0);
}

TEST_CASE("Loading picture: the game holds it and lets it go")
{
	Stage stage;
	REQUIRE(stage.ok);
	LoadingApp app(stage.exe());
	int goneAt = 0;
	app.onInit  = [](LoadingApp& a) { a.holdLoadingScreen(true); };
	app.onFrame = [&](LoadingApp& a, int frame)
	{
		a.setLoadingProgress(frame / 20.0f);
		if (frame == 20) a.holdLoadingScreen(false);
		if (goneAt == 0 && !a.loadingScreenUp()) { goneAt = frame; a.Quit(); }
	};
	CHECK(app.Run() == 0);
	CHECK(goneAt > 20);
	CHECK(goneAt <= 22);   // the game had the bar at its end already: nothing left to wait for
}

TEST_CASE("Loading picture: painted again when the system wiped it, although nothing moved")
{
	Stage stage;
	REQUIRE(stage.ok);
	if (HE::hiddenWindowRequested()) return;   // it has no window then
	SDL_SetEnvironmentVariable(SDL_GetEnvironment(), "HE_SPLASH_DUMP", (stage.dir / "e.bmp").string().c_str(), true);
	const auto painted = [&]
	{
		int n = 0;
		while (fs::exists(stage.dir / ("e" + std::to_string(n) + ".bmp"))) ++n;
		return n;
	};
	LoadingApp app(stage.exe());
	int still = 0, before = 0, after = 0, later = 0;
	app.onInit  = [](LoadingApp& a) { a.holdLoadingScreen(true); a.setLoadingProgress(0.5f); };
	app.onFrame = [&](LoadingApp& a, int frame)
	{
		SDL_Delay(10);
		if (frame == 10) still = painted();
		if (frame == 20)
		{
			before = painted();
			SDL_Event e{};   // Alt+Tab away and back: the window was wiped, its size is the same
			e.type            = SDL_EVENT_WINDOW_EXPOSED;
			e.window.windowID = SDL_GetWindowID(a.splashWindow());
			SDL_PushEvent(&e);
		}
		if (frame == 23) after = painted();
		if (frame == 30) { later = painted(); a.Quit(); }
	};
	CHECK(app.Run() == 0);
	SDL_UnsetEnvironmentVariable(SDL_GetEnvironment(), "HE_SPLASH_DUMP");
	CHECK(still > 0);
	CHECK(before == still);        // a bar that stands still paints nothing
	CHECK(after == before + 1);
	CHECK(later == after);
}

TEST_CASE("Loading picture: waits for what is still coming, and not for ever")
{
	// A game's DLSS that is not through yet: frames are quick, the picture stays.
	Stage stage;
	REQUIRE(stage.ok);
	LoadingApp app(stage.exe());
	int goneAt = 0;
	app.stillComing = [](LoadingApp& a) { return a.up.size() < 30; };
	app.onFrame = [&](LoadingApp& a, int frame)
	{
		SDL_Delay(5);
		if (goneAt == 0 && !a.loadingScreenUp()) { goneAt = frame; a.Quit(); }
	};
	CHECK(app.Run() == 0);
	CHECK(goneAt >= 32);   // two quick frames after it, and the bar's end
	CHECK(goneAt < 90);
}

TEST_CASE("Loading picture: the bar is full before the picture goes, and only then")
{
	Stage stage;
	REQUIRE(stage.ok);
	// Every picture that is painted, as files: the one place that shows what the player saw.
	const std::string dump = (stage.dir / "p.bmp").string();
	SDL_SetEnvironmentVariable(SDL_GetEnvironment(), "HE_SPLASH_DUMP", dump.c_str(), true);
	LoadingApp app(stage.exe());
	app.onFrame = [](LoadingApp& a, int) { SDL_Delay(30); if (!a.loadingScreenUp()) a.Quit(); };
	CHECK(app.Run() == 0);
	SDL_UnsetEnvironmentVariable(SDL_GetEnvironment(), "HE_SPLASH_DUMP");

	std::vector<float> bar;   // how much of it was white, picture by picture
	for (int i = 0;; ++i)
	{
		SDL_Surface* const shot = SDL_LoadBMP((stage.dir / ("p" + std::to_string(i) + ".bmp")).string().c_str());
		if (!shot) break;
		const HE::SplashLayout l = HE::splashLayout(shot->w, shot->h, 1.0f, 0, 0);
		int white = 0, all = 0;
		for (int x = static_cast<int>(l.bar.x) + 1; x < static_cast<int>(l.bar.x + l.bar.w) - 1; ++x, ++all)
		{
			Uint8 r = 0, g = 0, b = 0, a = 0;
			SDL_ReadSurfacePixel(shot, x, static_cast<int>(l.bar.y + l.bar.h * 0.5f), &r, &g, &b, &a);
			white += g > 200;
		}
		bar.push_back(static_cast<float>(white) / static_cast<float>(all));
		SDL_DestroySurface(shot);
	}
	REQUIRE(bar.size() > 5);
	CHECK(std::is_sorted(bar.begin(), bar.end()));            // never back
	CHECK(bar.back() == doctest::Approx(1.0f));
	CHECK(bar[bar.size() - 2] < 1.0f);                        // it is not full for long
	CHECK(bar[bar.size() - 2] > bar[bar.size() - 4]);         // ... and it ran there, it did not jump
	CHECK(bar[1] < 0.3f);
}

TEST_CASE("Loading picture: covers the window exactly, and goes where the player puts it")
{
	Stage stage;
	REQUIRE(stage.ok);
	if (HE::hiddenWindowRequested()) return;   // it has no window then
	LoadingApp app(stage.exe());
	const auto covers = [](LoadingApp& a)
	{
		SDL_Rect g{}, s{};
		SDL_Window* const game = a.window()->GetNativeWindow();
		SDL_Window* const splash = a.splashWindow();
		return splash && SDL_GetWindowPosition(game, &g.x, &g.y) && SDL_GetWindowSize(game, &g.w, &g.h)
		    && SDL_GetWindowPosition(splash, &s.x, &s.y) && SDL_GetWindowSize(splash, &s.w, &s.h)
		    && g.x == s.x && g.y == s.y && g.w == s.w && g.h == s.h;
	};
	std::vector<bool> covered;
	app.onInit  = [&](LoadingApp& a) { a.holdLoadingScreen(true); covered.push_back(covers(a)); };
	app.onFrame = [&](LoadingApp& a, int frame)
	{
		if (frame == 2) SDL_SetWindowPosition(a.window()->GetNativeWindow(), 210, 130);
		if (frame == 3) covered.push_back(covers(a));
		if (frame == 4) SDL_SetWindowSize(a.window()->GetNativeWindow(), 800, 450);
		if (frame == 5) covered.push_back(covers(a));
		if (frame == 6) a.Quit();
	};
	CHECK(app.Run() == 0);
	CHECK(covered == std::vector<bool>{ true, true, true });
}

TEST_CASE("Loading picture: quitting while it is held ends the application, picture and all")
{
	Stage stage;
	REQUIRE(stage.ok);
	LoadingApp app(stage.exe());
	app.onInit  = [](LoadingApp& a) { a.holdLoadingScreen(true); };
	app.onFrame = [](LoadingApp& a, int frame) { if (frame == 3) a.Quit(); };
	CHECK(app.Run() == 0);
	CHECK(app.up.size() == 3);
	CHECK(SDL_WasInit(SDL_INIT_VIDEO) == 0);   // both windows closed, in the right order
}

TEST_CASE("Loading picture: a script that quits before the first frame is heard")
{
	Stage stage;
	REQUIRE(stage.ok);
	LoadingApp app(stage.exe());
	app.onInit = [](LoadingApp& a) { a.Quit(); };
	CHECK(app.Run() == 0);
	CHECK(app.up.empty());
}

TEST_CASE("Loading picture: a window manager that gives it another size is asked once, not at every repaint")
{
	Stage stage;
	REQUIRE(stage.ok);
	if (HE::hiddenWindowRequested()) return;   // it has no window then
	static int scaled;   // how often the picture was scaled for a new size
	scaled = 0;
	const int sink = HE::Log::addSink([](const HE::Log::Record& r, void*)
		{ if (std::string(r.message).find("took the window's new size") != std::string::npos) ++scaled; }, nullptr);
	LoadingApp app(stage.exe());
	app.onInit  = [](LoadingApp& a) { a.holdLoadingScreen(true); };
	app.onFrame = [](LoadingApp& a, int frame)
	{
		if (frame == 1)
		{
			SDL_SetWindowMaximumSize(a.splashWindow(), 700, 400);   // what a tiling one does, more or less
			SDL_SetWindowSize(a.window()->GetNativeWindow(), 800, 450);
		}
		for (int i = 0; i < 5; ++i) HE::startupPulse();
		if (frame == 10) a.Quit();
	};
	CHECK(app.Run() == 0);
	HE::Log::removeSink(sink);
	CHECK(app.up.size() == 10);
	CHECK(scaled == 1);
}

// Where SDL draws a window surface through GL, the splash's own renderer takes the current
// context. Needs a driver that does so and a machine with EGL: Linux, on SDL's off-screen
// driver. Elsewhere there is nothing to see.
TEST_CASE("Loading picture: the engine's GL context stays the current one")
{
	if (HE::hiddenWindowRequested()) return;
	for (const HE::SplashStyle style : { HE::SplashStyle::Fullscreen, HE::SplashStyle::Panel })
	{
		Stage stage("offscreen");
		REQUIRE(stage.ok);
		LoadingApp app(stage.exe());
		app.style   = style;
		app.backend = HE::RendererBackend::OpenGL;
		int  other = 0, major = 0;
		bool splash = false;
		const auto look = [&](LoadingApp& a)
		{
			splash = splash || a.splashWindow();
			other += SDL_GL_GetCurrentContext() != static_cast<SDL_GLContext>(a.window()->GetGLContext());
			SDL_GL_GetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, &major);   // for the next context somebody makes
		};
		app.onInit  = look;
		app.onFrame = [&](LoadingApp& a, int frame) { look(a); if (frame == 5) a.Quit(); };
		int code = -1;
		try { code = app.Run(); }
		catch (const std::exception& e) { MESSAGE("no GL here: ", std::string(e.what())); return; }
		CHECK(code == 0);
		CHECK(splash);
		CHECK(other == 0);
		CHECK(major == 4);
	}
}

TEST_CASE("Loading picture: closing it closes the application")
{
	Stage stage;
	REQUIRE(stage.ok);
	if (HE::hiddenWindowRequested()) return;   // it has no window then
	LoadingApp app(stage.exe());
	app.onInit = [](LoadingApp& a)
	{
		SDL_Event e{};
		e.type            = SDL_EVENT_WINDOW_CLOSE_REQUESTED;
		e.window.windowID = SDL_GetWindowID(a.splashWindow());
		REQUIRE(e.window.windowID != 0);
		SDL_PushEvent(&e);
	};
	CHECK(app.Run() == 0);
	CHECK(app.up.empty());                     // not one frame had to be waited for
}

TEST_CASE("Loading picture: gone before the box when a frame fails")
{
	Stage stage;
	REQUIRE(stage.ok);
	// Only where the box is written to the log: SDL's is a real one, whatever the driver.
	if (!HE::hiddenWindowRequested()) return;
	LoadingApp app(stage.exe());
	app.onInit  = [](LoadingApp& a) { a.holdLoadingScreen(true); };
	app.onFrame = [](LoadingApp&, int) { throw std::runtime_error("this frame fails"); };
	CHECK(app.Run() == 0);
	CHECK(app.up.size() == 1);
}

TEST_CASE("Loading picture: an application that draws on events only does not stay under it")
{
	Stage stage;
	REQUIRE(stage.ok);
	LoadingApp app(stage.exe());
	app.eventDriven = true;
	int goneAt = 0;
	app.onFrame = [&](LoadingApp& a, int frame)
	{
		SDL_Delay(frame == 1 ? 1100 : 10);   // past the second in which such an app always draws
		if (goneAt == 0 && !a.loadingScreenUp()) { goneAt = frame; a.Quit(); }
	};
	CHECK(app.Run() == 0);
	CHECK(goneAt >= 4);
	CHECK(goneAt < 60);
}

TEST_CASE("Splash panel: gone after the first presented frame, not before it")
{
	Stage stage;
	REQUIRE(stage.ok);
	LoadingApp app(stage.exe());
	app.style   = HE::SplashStyle::Panel;
	app.onFrame = [](LoadingApp& a, int frame) { if (frame == 3) a.Quit(); };
	CHECK(app.Run() == 0);
	CHECK(app.up == std::vector<bool>{ true, false, false });
}
