#include "doctest.h"
#include "TestFsUtil.h"
#include <Application/Application.h>
#include <Diagnostics/GlobalState.h>
#include <SDL3/SDL.h>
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

		HE::SplashStyle                         style = HE::SplashStyle::Fullscreen;
		std::function<void(LoadingApp&)>        onInit;
		std::function<void(LoadingApp&, int)>   onFrame;     // the frame's number, from 1
		std::vector<bool>                       up;          // per frame: was the splash there?
		std::vector<SDL_Keycode>                keysHeard;
		int                                     otherWindows = 0;   // events of a window that is not the application's
		int                                     focusLost = 0;
		bool                                    eventDriven = false;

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
			HE::ApplicationConfig c;
			c.backend            = HE::RendererBackend::Software;   // a plain window, no graphics API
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
		Stage()
		{
			fs::create_directories(dir);
			GlobalState::useShippedConfig(dir);
			SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "dummy");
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
	int  focusLostUnderIt = -1;
	app.onFrame = [&](LoadingApp& a, int frame)
	{
		if (frame == 1)
		{
			ownWindow         = a.splashWindow() != nullptr;
			windowBehindShown = !(SDL_GetWindowFlags(a.window()->GetNativeWindow()) & SDL_WINDOW_HIDDEN);
			a.pressKey(SDLK_A);               // polled by frame 2, still under the picture
		}
		if (frame == 2)
		{
			focusLostUnderIt = a.focusLost;
			a.pressKey(SDLK_B);               // in the queue when the picture goes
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
		if (frame == 3)
		{
			gone = a.splashWindow() == nullptr;
			a.pressKey(SDLK_C);
		}
		if (frame == 5) a.Quit();
	};
	CHECK(app.Run() == 0);
	REQUIRE(app.up.size() == 5);
	CHECK(app.up == std::vector<bool>{ true, true, false, false, false });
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
	app.onInit  = [](LoadingApp& a) { a.holdLoadingScreen(true); };
	app.onFrame = [](LoadingApp& a, int frame)
	{
		a.setLoadingProgress(frame / 20.0f);
		if (frame == 20) a.holdLoadingScreen(false);
		if (frame == 22) a.Quit();
	};
	CHECK(app.Run() == 0);
	REQUIRE(app.up.size() == 22);
	for (int i = 0; i < 20; ++i) CHECK(app.up[i]);
	CHECK_FALSE(app.up[20]);
	CHECK_FALSE(app.up[21]);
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
	app.onFrame = [](LoadingApp& a, int frame)
	{
		if (frame == 1) SDL_Delay(1100);   // past the second in which such an app always draws
		if (frame == 5) a.Quit();
	};
	CHECK(app.Run() == 0);
	CHECK(app.up == std::vector<bool>{ true, true, true, false, false });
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
