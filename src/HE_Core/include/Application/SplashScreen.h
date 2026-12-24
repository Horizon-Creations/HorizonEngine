#pragma once
#include "Types/Defines.h"
#include "Renderer/UIFont.h"
#include <cstdint>
#include <future>
#include <string>

struct SDL_Window;
struct SDL_Renderer;
struct SDL_Surface;
struct SDL_Texture;

namespace HE
{
	// Panel: a small branded window in the middle of the screen, over everything.
	// Fullscreen: the loading picture of a game. It takes the place of the primary
	// window (the whole display when that one is fullscreen), shows the project's
	// picture, a thin bar and the subtitle, and no word of the engine's.
	enum class SplashStyle : uint8_t { Panel, Fullscreen };

	// What the splash shows. Everything is optional: with no logo and no text it
	// still draws a branded panel, and with no window at all (headless, no video
	// driver) the whole thing quietly does nothing — see SplashScreen::open.
	struct SplashConfig
	{
		// OFF by default, and that default is the point. This struct lives in
		// HorizonCore, which every host links — a shipped game included. With it
		// on by default, every exported game opened a window carrying the Horizon
		// wordmark before its own first frame: the engine advertising itself
		// inside someone else's product. A host that wants a splash asks for one.
		bool        enabled = false;
		SplashStyle style   = SplashStyle::Panel;
		std::string title;      // big line under the logo, e.g. "Horizon Engine Editor" (panel only)
		std::string subtitle;   // small line under that, e.g. 0.3.0 "Aurora"
		// Absolute path to a PNG. Empty (or unreadable) → the panel draws without
		// a logo rather than refusing to open.
		std::string logoPath;
		int         width  = 520;   // logical points; the drawing scales to pixels (panel only)
		int         height = 268;
	};

	// Where things go on the loading picture (SplashStyle::Fullscreen), in pixels of
	// a width x height surface. density is the display's scale (1.0, 1.25, 2.0 ...).
	struct SplashLayout
	{
		struct Rect { float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f; };
		Rect  crop;                 // the part of the picture that is seen, in the PICTURE's pixels
		Rect  bar;
		float textX = 0.0f, textBaseline = 0.0f, textPx = 0.0f;
	};
	HE_API SplashLayout splashLayout(int width, int height, float density, int pictureW, int pictureH);

	// When an open splash may go. No window and no clock of its own, so a test can
	// walk it through a start. Times are in seconds, from any one clock.
	class HE_API SplashLife
	{
	public:
		// A script that holds the picture and forgets to let go must not lock the
		// player out. Counted from the moment nothing else keeps the picture up.
		static constexpr double kHoldLimitSeconds = 60.0;
		// The first frame is not the end of the loading: the pipelines of the
		// materials that streamed in during it are built by the second one, which
		// takes seconds again. The game is there when two frames in a row were quick
		// and nothing is left to load.
		static constexpr double kCalmFrameSeconds = 0.25;
		static constexpr int    kCalmFrames       = 2;
		// ... and a machine too slow for that, or a world that never stops streaming,
		// is shown anyway after this many frames and this long.
		static constexpr int    kPatienceFrames   = 10;
		static constexpr double kPatienceSeconds  = 10.0;

		// untilCalm false: gone after the first frame that was presented.
		explicit SplashLife(bool untilCalm = false) : m_untilCalm(untilCalm) {}

		void hold(bool on) { m_held = on; }
		bool held() const { return m_held; }
		void framePresented(double now, double frameSeconds, bool assetsLoading);
		// Asked after every frame. reason() then says why, for the log.
		bool done(double now);
		const char* reason() const { return m_reason; }

	private:
		bool        m_untilCalm = false;
		bool        m_held      = false;
		int         m_frames    = 0;
		int         m_calm      = 0;
		double      m_firstAt   = 0.0;
		double      m_readyAt   = -1.0;
		const char* m_reason    = "not yet";
	};

	// A window that stands in for the application while it starts.
	//
	// It exists because the interesting part of startup happens BEFORE there is
	// anything to look at: the primary window is created first and the Metal/GL
	// renderer takes over a second to come up behind it, so the first thing a
	// user saw was a black 1600x900 rectangle with no explanation. This window
	// opens ahead of all of that and reports each step.
	//
	// It is deliberately independent of the engine's own renderer — its own SDL
	// window and 2D renderer, its own font atlas — because everything it has to
	// survive (a renderer that takes seconds, a renderer that throws) is exactly
	// what it cannot depend on.
	//
	// Not thread-safe, and not meant to be: it is driven from the main thread
	// between the initialisation steps it reports.
	class HE_API SplashScreen
	{
	public:
		SplashScreen() = default;
		~SplashScreen();

		SplashScreen(const SplashScreen&)            = delete;
		SplashScreen& operator=(const SplashScreen&) = delete;

		// Whether open() will try at all: enabled, not switched off by HE_NO_SPLASH,
		// not a hidden run. Decides whether the primary window starts hidden.
		static bool wanted(const SplashConfig& cfg);

		// Start reading the picture on a worker thread (the file and the PNG decoder
		// only, nothing of SDL), for a caller that has the primary window to create
		// before it can open(). A 4K picture takes as long to decode as that.
		void preload(const SplashConfig& cfg);

		// Opens the window and paints the first frame. Never throws and never
		// fails hard: a machine with no video driver, no font or no logo gets
		// less of a splash, or none, and startup continues either way. The
		// return value is for logging, not for branching on.
		// `primary` is the window whose place the fullscreen form takes.
		bool open(const SplashConfig& cfg, SDL_Window* primary = nullptr);

		// The same splash on a surface of this many pixels instead of a window, for
		// tests and for hidden runs that want its timing (HE_SPLASH_LOG_ONLY).
		bool openOffscreen(const SplashConfig& cfg, int pixelW, int pixelH, float density);

		bool        isOpen() const { return m_renderer != nullptr; }
		SplashStyle style()  const { return m_cfg.style; }
		// Null while closed and for an off-screen splash.
		SDL_Window* window() const { return m_window; }

		// Fullscreen form: cover the primary window as it is now (it went
		// fullscreen, its display changed its mode) and wherever it goes from here.
		// The splash has to be closed before that window is.
		void placeOver(SDL_Window* primary);

		// Name the step that is about to run and repaint. `progress` is 0..1 for
		// the bar; a negative value leaves the bar where it is, and it never goes
		// back. `until` is where the bar stands when the step is over: pulse()
		// moves it towards that.
		void setStatus(const std::string& text, float progress = -1.0f, float until = -1.0f);

		// A piece of the current step is done (see startupPulse). Repaints at most
		// every 40 ms, so a hundred pipelines cost a handful of repaints.
		void pulse(float stepFraction = 0.0f);

		// The game reports its own loading, 0..1: the bar goes from where it was at
		// the first call to its end, and the engine's own steps no longer move it.
		void setGameProgress(float progress);

		// Paint what changed since the last repaint, if anything did.
		void repaintIfDue();
		// The system wiped the window (it was hidden and came back): the next
		// repaintIfDue() paints although nothing changed.
		void exposed() { m_drawnAt = -1.0f; m_lastDrawNs = 0; }

		float progress() const { return m_progress; }

		// What is on the splash right now, as a BMP. False when it could not be written.
		bool saveImage(const std::string& path) const;

		// Takes the window down. Idempotent, and called by the destructor. Do it
		// explicitly before anything else wants the screen — an always-on-top
		// window will otherwise sit over a message box.
		void close();

		// True if the splash's 2D renderer created an OpenGL context. The caller
		// has to make its own context current again after close(), because
		// destroying that renderer leaves no context bound.
		bool usedGL() const { return m_usedGL; }

		// A font atlas baked at one pixel size, plus its texture. Two of them:
		// baking at the size a line is actually drawn at is the difference
		// between crisp and smeared, and there are only two sizes on the panel.
		struct Face
		{
			BakedUIFont  baked;
			SDL_Texture* tex = nullptr;
		};

	private:
		// One repaint. Pumps the OS event queue (without draining it — the queue
		// belongs to the engine's input system) so the window keeps rendering
		// and the OS does not mark the process unresponsive.
		void draw();
		void drawPanel();
		void drawPicture();

		bool  createWindow(int width, int height, uint64_t extraFlags);
		void  loadLogo();       // panel: cropped to its artwork, as a texture
		void  loadPicture();    // fullscreen: kept as a surface, scaled per size
		void  buildBackground();
		void  follow();         // see placeOver
		void  registerForPulses();

		struct Decoded { unsigned char* rgba = nullptr; int w = 0, h = 0, channels = 0; };
		static Decoded decode(const std::string& path);
		Decoded        decoded();   // preload's result, or decoded now

		bool  makeFace(Face& face, float pixelSize);
		// Draws `s` with its BASELINE at y (pixels), left edge at x, and returns
		// the advance width. A face that failed to bake draws nothing but still
		// measures, so centring never divides by a lie.
		float text(const Face& face, const std::string& s, float x, float y,
		           unsigned char r, unsigned char g, unsigned char b, unsigned char a);
		float textWidth(const Face& face, const std::string& s) const;

		SDL_Window*   m_window     = nullptr;
		SDL_Window*   m_over       = nullptr; // placeOver's window, not ours
		SDL_Surface*  m_offscreen  = nullptr; // openOffscreen: what m_renderer draws into
		SDL_Renderer* m_renderer   = nullptr;
		SDL_Texture*  m_logo       = nullptr;
		int           m_logoW      = 0;
		int           m_logoH      = 0;
		std::future<Decoded> m_decoding;      // see preload
		SDL_Surface*  m_picture    = nullptr; // fullscreen: the project's picture, full size
		SDL_Texture*  m_background = nullptr; // ... and scaled once to the window's pixels
		int           m_builtW = 0, m_builtH = 0;   // ... these pixels
		int           m_askedW = 0, m_askedH = 0;   // the size this window was last given, see follow
		SplashLayout  m_layout;
		Face          m_faceBig;              // the title line
		Face          m_faceSmall;            // subtitle + status

		SplashConfig  m_cfg;
		std::string   m_status;
		float         m_progress    = 0.0f;
		float         m_until       = 0.0f;   // where the running step ends on the bar
		float         m_stepFrom    = 0.0f;   // ... and where it began
		float         m_gameFrom    = -1.0f;  // see setGameProgress; negative = not called yet
		uint64_t      m_lastDrawNs  = 0;
		float         m_drawnAt     = -1.0f;  // the bar as last painted
		float         m_scale       = 1.0f;   // pixels per logical point
		int           m_dumpIndex   = 0;      // HE_SPLASH_DUMP frame counter
		bool          m_usedGL      = false;
		bool          m_ownsVideo   = false;  // we called SDL_InitSubSystem(VIDEO)
	};

	// "One more piece of the start-up is done": a pipeline built, a shader
	// compiled. For the render backends, whose first frames spend seconds in such
	// pieces with nobody else on the main thread to move the loading bar.
	// `stepFraction` > 0 says how far the running step (the renderer's start) is.
	// Costs an atomic load once the splash is gone; ignored off the main thread.
	HE_API void startupPulse(float stepFraction = 0.0f);

	// A message box is about to come up and wait for an answer. The panel form lies on
	// top of everything in the middle of the screen, where the box opens: from here on it
	// lies below. Nothing once the splash is gone, or off the main thread.
	HE_API void splashBelowDialogs();
}
