#include "Application/SplashScreen.h"
#include "Diagnostics/Log.h"
#include "Window/Window.h"   // hiddenWindowRequested
#include "Platform/BuildProfile.h"   // HE_FEATURE_TEST_HOOKS: HE_NO_SPLASH, HE_SPLASH_DUMP, HE_SPLASH_LOG_ONLY

// PNG only, and this is HorizonCore's ONE copy of the decoder: AppIcon.cpp reads
// the generated window icon back through the same symbols, so it must not be
// file-local (it was, until there were two readers). Still not exported — the
// library's own translation units share it, nothing outside sees stb_image.
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include <stb_image.h>

#include <SDL3/SDL.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <thread>
#include <vector>

#ifdef _WIN32
#  include <windows.h>   // DisableProcessWindowsGhosting
#endif

namespace HE
{
namespace
{
	// Brand palette, sampled from HC_Logo.png (the same three values
	// scripts/dmg_assets/gen_assets.py uses for the installer artwork).
	constexpr SDL_Color kIvory = { 240, 230, 206, 255 };
	constexpr SDL_Color kGold  = { 234, 194,  78, 255 };
	constexpr SDL_Color kAmber = { 206, 124,  36, 255 };

	// Panel: near-black at the top fading to a warm near-black at the bottom, so
	// the gold reads as lit rather than pasted on.
	constexpr SDL_Color kBgTop    = {  16,  18,  24, 255 };
	constexpr SDL_Color kBgBottom = {  28,  22,  18, 255 };
	constexpr SDL_Color kBorder   = {  58,  50,  40, 255 };
	constexpr SDL_Color kTrack    = {  40,  36,  30, 255 };
	constexpr SDL_Color kMuted    = { 150, 142, 126, 255 };

	// Logical (point) layout. Everything is multiplied by the pixel scale when
	// it is drawn, so the panel is the same physical size on a Retina display
	// and on a 1:1 one — and crisp on both.
	constexpr float kPadding   = 26.0f;
	constexpr float kLogoTop   = 26.0f;
	constexpr float kLogoMaxW  = 320.0f;
	// The height is what actually binds — the wordmark is half again as wide as
	// it is tall, so the width cap never comes into play at this panel size.
	constexpr float kLogoMaxH  = 112.0f;
	constexpr float kTitlePx   = 17.0f;
	constexpr float kSmallPx   = 12.0f;
	constexpr float kBarH      = 4.0f;

	void fillRect(SDL_Renderer* r, float x, float y, float w, float h, SDL_Color c)
	{
		const SDL_FRect rect{ x, y, w, h };
		SDL_SetRenderDrawColor(r, c.r, c.g, c.b, c.a);
		SDL_RenderFillRect(r, &rect);
	}

	SDL_Color lerp(SDL_Color a, SDL_Color b, float t)
	{
		const auto mix = [t](unsigned char x, unsigned char y) {
			return static_cast<unsigned char>(x + (y - x) * t + 0.5f);
		};
		return { mix(a.r, b.r), mix(a.g, b.g), mix(a.b, b.b), mix(a.a, b.a) };
	}

	// The loading picture's own colours: plain white over the picture, so the bar
	// belongs to no brand but the game's.
	constexpr SDL_Color kPictureBar   = { 255, 255, 255, 235 };
	constexpr SDL_Color kPictureTrack = { 255, 255, 255,  70 };

	constexpr uint64_t kRepaintNs    = 40'000'000;   // pulses repaint at most this often
	constexpr float    kPulseShare   = 0.03f;        // of what is left of the step, per pulse

#if HE_FEATURE_TEST_HOOKS
	bool envOn(const char* name)
	{
		const char* v = SDL_getenv(name);
		return v && *v && *v != '0';
	}
#endif

	// Where the primary window is, or will be once it is shown: SDL defers
	// fullscreen on a hidden window, so that one still reports its windowed size.
	SDL_Rect placeOf(SDL_Window* w)
	{
		SDL_Rect r{ 0, 0, 1280, 720 };
		const SDL_WindowFlags flags = SDL_GetWindowFlags(w);
		if ((flags & SDL_WINDOW_FULLSCREEN) && (flags & SDL_WINDOW_HIDDEN) &&
		    SDL_GetDisplayBounds(SDL_GetDisplayForWindow(w), &r))
			return r;
		SDL_GetWindowPosition(w, &r.x, &r.y);
		SDL_GetWindowSize(w, &r.w, &r.h);
		return r;
	}

	// The splash opens and repaints in the middle of the engine's own GL work. Where SDL
	// draws a window surface through GL (Linux, X11 and Wayland) the "software" renderer
	// makes a context of its own current without saying so, and leaves the attributes for
	// the next context at 2.1 without the core profile. The engine would then build
	// everything it has in the splash's context. This puts both back.
	struct KeepGL
	{
		SDL_Window*   window  = SDL_GL_GetCurrentWindow();
		SDL_GLContext context = SDL_GL_GetCurrentContext();
		int           profile = 0, major = 0, minor = 0;
		KeepGL()
		{
			if (!context) return;
			SDL_GL_GetAttribute(SDL_GL_CONTEXT_PROFILE_MASK,  &profile);
			SDL_GL_GetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, &major);
			SDL_GL_GetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, &minor);
		}
		~KeepGL()
		{
			if (!context || SDL_GL_GetCurrentContext() == context) return;
			SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK,  profile);
			SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, major);
			SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, minor);
			SDL_GL_MakeCurrent(window, context);
		}
	};

	// See startupPulse. The thread is written before the pointer is published.
	std::atomic<SplashScreen*> g_pulseSplash{ nullptr };
	std::thread::id            g_pulseThread;
} // namespace

void startupPulse(float stepFraction)
{
	SplashScreen* const s = g_pulseSplash.load(std::memory_order_acquire);
	if (s && std::this_thread::get_id() == g_pulseThread) s->pulse(stepFraction);
}

void splashBelowDialogs()
{
	SplashScreen* const s = g_pulseSplash.load(std::memory_order_acquire);
	if (s && std::this_thread::get_id() == g_pulseThread && s->window())
		SDL_SetWindowAlwaysOnTop(s->window(), false);
}

SplashLayout splashLayout(int width, int height, float density, int pictureW, int pictureH)
{
	SplashLayout l;
	const float W = static_cast<float>(std::max(width, 1));
	const float H = static_cast<float>(std::max(height, 1));
	const float S = density > 0.0f ? density : 1.0f;

	// Cover: the largest centred part of the picture with the surface's shape.
	if (pictureW > 0 && pictureH > 0)
	{
		const float pw = static_cast<float>(pictureW), ph = static_cast<float>(pictureH);
		const float scale = std::max(W / pw, H / ph);
		l.crop.w = std::min(pw, W / scale);
		l.crop.h = std::min(ph, H / scale);
		l.crop.x = (pw - l.crop.w) * 0.5f;
		l.crop.y = (ph - l.crop.h) * 0.5f;
	}

	// The margin and the text follow the height, so they look the same in every
	// aspect ratio; the density keeps both readable on a small dense display.
	const float margin = H * 0.05f;
	l.bar.w = W - 2.0f * margin;
	l.bar.h = std::max(std::round(3.0f * S), std::round(H / 360.0f));
	l.bar.x = margin;
	l.bar.y = std::round(H - margin - l.bar.h);
	l.textPx       = std::round(std::max(18.0f * S, H / 26.0f));   // H / 50 had letters 12 px high on a 1440p screen
	l.textX        = margin;
	l.textBaseline = std::round(l.bar.y - l.textPx * 0.55f);
	return l;
}

void SplashLife::framePresented(double now, double frameSeconds, bool assetsLoading)
{
	if (m_frames++ == 0) m_firstAt = now;
	m_calm = (frameSeconds < kCalmFrameSeconds && !assetsLoading) ? m_calm + 1 : 0;
}

bool SplashLife::done(double now)
{
	if (m_frames == 0) return false;
	if (m_readyAt < 0.0)
	{
		const double shown = now - m_firstAt;
		if (!m_untilCalm)                    m_reason = "first frame presented";
		else if (m_calm >= kCalmFrames)      m_reason = "frames are quick and nothing is loading";
		else if ((m_frames >= kPatienceFrames && shown >= kPatienceSeconds) || shown >= kHoldLimitSeconds)
			m_reason = "waited long enough for quick frames";
		else return false;
		m_readyAt = now;
	}
	if (!m_held) return true;
	if (now - m_readyAt < kHoldLimitSeconds) return false;
	m_reason = "held too long by the game";
	return true;
}

SplashScreen::~SplashScreen() { close(); }

bool SplashScreen::wanted(const SplashConfig& cfg)
{
	if (!cfg.enabled) return false;
#if HE_FEATURE_TEST_HOOKS
	// The escape hatch. The splash also decides whether the primary window is
	// held back, and that is the part that could go wrong on a platform nobody
	// has run this on yet — so there has to be a way to get the old behaviour
	// back without a new build. Dev builds only (HE_FEATURE_TEST_HOOKS): a
	// release game's splash is the project's choice.
	if (envOn("HE_NO_SPLASH")) return false;
	// A hidden run that wants the splash's timing and none of its window.
	if (HE::hiddenWindowRequested() && envOn("HE_SPLASH_LOG_ONLY")) return true;
#endif
	// Hidden mode: the splash is its own window, the one piece of startup that
	// would still pop up with the primary window held back. Checked here and not
	// by each application's config, so the editor and a game with
	// game.splashEnabled are covered by the same line.
	return !HE::hiddenWindowRequested();
}

bool SplashScreen::open(const SplashConfig& cfg, SDL_Window* primary)
{
	if (!cfg.enabled || isOpen()) return false;
	if (!wanted(cfg))
	{
#if HE_FEATURE_TEST_HOOKS   // neither exists in a release build, and neither does its name
		HE_LOG_INFO(Core, "%s", HE::hiddenWindowRequested() ? "Splash: off in hidden mode"
		                                                    : "Splash: disabled by HE_NO_SPLASH");
#endif
		return false;
	}
	const KeepGL   keepGL;
	const bool     full  = cfg.style == SplashStyle::Fullscreen && primary;
	const SDL_Rect place = full ? placeOf(primary) : SDL_Rect{};
	if (HE::hiddenWindowRequested())   // HE_SPLASH_LOG_ONLY
	{
		const float s = primary ? SDL_GetWindowDisplayScale(primary) : 1.0f;
		return openOffscreen(cfg, full ? place.w : static_cast<int>(cfg.width * s),
		                     full ? place.h : static_cast<int>(cfg.height * s), s);
	}
	m_cfg = cfg;
	if (!full) m_cfg.style = SplashStyle::Panel;
	m_cfg.width  = std::clamp(m_cfg.width,  200, 1200);
	m_cfg.height = std::clamp(m_cfg.height, 120,  900);

	// Refcounted — the primary Window's SDL_Init(VIDEO) counts its own, and
	// close() gives our reference back. Everything from here on is best-effort:
	// a machine that cannot open this window still has to start.
	if (!SDL_InitSubSystem(SDL_INIT_VIDEO))
	{
		HE_LOG_INFO(Core, "Splash: no video subsystem (%s) — starting without it",
		            SDL_GetError());
		return false;
	}
	m_ownsVideo = true;

	// Created hidden so it can be put in place before it is ever seen; a borderless
	// window that first appears wherever the OS felt like putting it and then
	// jumps to the middle is worse than no splash.
	//
	// Only the panel is always on top. The loading picture covers a whole display,
	// and a player who switches to another program must not find it in front of
	// that one; it stays above the game's window because that window owns it
	// (Window::ShowBehind).
	//
	// macOS counts a window behind an opaque one as occluded, and its Metal layer then
	// gives out no drawable, one second of waiting per frame (Application::Run says so at
	// WaitForFrame): no frame of the game would ever be quick, and the picture would stay
	// its ten seconds of patience. A window that says it is not opaque hides nothing; what
	// is painted into it still is.
#ifdef __APPLE__
	constexpr uint64_t kOverTheGame = SDL_WINDOW_TRANSPARENT;
#else
	constexpr uint64_t kOverTheGame = 0;
#endif
	if (!createWindow(full ? place.w : m_cfg.width, full ? place.h : m_cfg.height,
	                  full ? kOverTheGame : SDL_WINDOW_ALWAYS_ON_TOP))
	{
		close();
		return false;
	}
	m_askedW = place.w;
	m_askedH = place.h;
	if (full) SDL_SetWindowPosition(m_window, place.x, place.y);
	else      SDL_SetWindowPosition(m_window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);

	if (full)
	{
#ifdef _WIN32
		// The main thread is about to be inside the graphics driver for seconds at a
		// time. Windows replaces a window that answers nothing for 5 s with a pale
		// ghost and "(Not Responding)", and no amount of pumping between the steps
		// helps against one long step. For the rest of the process, which is what a
		// game wants; the editor's panel leaves it alone, because a hung EDITOR
		// should say so.
		DisableProcessWindowsGhosting();
#endif
		m_scale = SDL_GetWindowDisplayScale(m_window);
		if (m_scale < 0.25f || m_scale > 8.0f) m_scale = 1.0f;
		loadPicture();
		buildBackground();
	}
	else
	{
		// The scale is measured, not assumed: the output size already accounts for
		// HiDPI on the paths that have it and for the ones that do not.
		int ow = 0, oh = 0;
		SDL_GetCurrentRenderOutputSize(m_renderer, &ow, &oh);
		m_scale = (ow > 0 && m_cfg.width > 0)
		        ? static_cast<float>(ow) / static_cast<float>(m_cfg.width)
		        : 1.0f;
		if (m_scale < 0.25f || m_scale > 8.0f) m_scale = 1.0f;
		makeFace(m_faceBig,   kTitlePx * m_scale);
		makeFace(m_faceSmall, kSmallPx * m_scale);
		loadLogo();
	}

	SDL_ShowWindow(m_window);
	// Raised explicitly: on a cold launch the window manager has no reason yet
	// to believe this process should be in front.
	SDL_RaiseWindow(m_window);
	draw();
	registerForPulses();
	const char* rname = SDL_GetRendererName(m_renderer);
	HE_LOG_INFO(Core, "Splash: %s, %dx%d at %.2fx via '%s'", full ? "loading picture" : "panel",
	            full ? place.w : m_cfg.width, full ? place.h : m_cfg.height, m_scale,
	            rname ? rname : "?");
	return true;
}

bool SplashScreen::openOffscreen(const SplashConfig& cfg, int pixelW, int pixelH, float density)
{
	if (isOpen()) return false;
	m_cfg       = cfg;
	m_scale     = density > 0.0f ? density : 1.0f;
	m_offscreen = SDL_CreateSurface(std::max(pixelW, 1), std::max(pixelH, 1), SDL_PIXELFORMAT_XRGB8888);
	m_renderer  = m_offscreen ? SDL_CreateSoftwareRenderer(m_offscreen) : nullptr;
	if (!m_renderer)
	{
		HE_LOG_WARN(Core, "Splash: no off-screen renderer (%s)", SDL_GetError());
		close();
		return false;
	}
	SDL_SetRenderDrawBlendMode(m_renderer, SDL_BLENDMODE_BLEND);
	if (m_cfg.style == SplashStyle::Fullscreen)
	{
		loadPicture();
		buildBackground();
	}
	else
	{
		m_cfg.width  = static_cast<int>(pixelW / m_scale);
		m_cfg.height = static_cast<int>(pixelH / m_scale);
		makeFace(m_faceBig,   kTitlePx * m_scale);
		makeFace(m_faceSmall, kSmallPx * m_scale);
		loadLogo();
	}
	draw();
	registerForPulses();
	HE_LOG_INFO(Core, "Splash: off screen only, %dx%d at %.2fx", pixelW, pixelH, m_scale);
	return true;
}

void SplashScreen::registerForPulses()
{
	g_pulseThread = std::this_thread::get_id();
	g_pulseSplash.store(this, std::memory_order_release);
}

void SplashScreen::placeOver(SDL_Window* primary)
{
	if (!m_window || m_cfg.style != SplashStyle::Fullscreen) return;
	m_over = primary;
	follow();
	if (m_drawnAt < 0.0f) draw();
}

void SplashScreen::follow()
{
	if (!m_over || (SDL_GetWindowFlags(m_over) & SDL_WINDOW_MINIMIZED)) return;
	const SDL_Rect want = placeOf(m_over), have = placeOf(m_window);
	if (want.x != have.x || want.y != have.y) SDL_SetWindowPosition(m_window, want.x, want.y);
	const KeepGL keepGL;
	// Asked once per size. A window manager that sizes windows itself (a tiling one)
	// gives another, and asking again at every pulse would wait for it every time, 0.1 s
	// on X11, and scale the picture anew.
	if (want.w != m_askedW || want.h != m_askedH)
	{
		m_askedW = want.w;
		m_askedH = want.h;
		SDL_SetWindowSize(m_window, want.w, want.h);
		SDL_SyncWindow(m_window);
	}
	int w = 0, h = 0;
	SDL_GetCurrentRenderOutputSize(m_renderer, &w, &h);
	if (w <= 0 || h <= 0 || (w == m_builtW && h == m_builtH)) return;
	m_scale = SDL_GetWindowDisplayScale(m_window);
	if (m_scale < 0.25f || m_scale > 8.0f) m_scale = 1.0f;
	buildBackground();
	exposed();   // the new size is not painted yet, and that does not wait for the next repaint that is due
	HE_LOG_INFO(Core, "Splash: took the window's new size, %dx%d", w, h);
}

bool SplashScreen::createWindow(int width, int height, uint64_t extraFlags)
{
	m_window = SDL_CreateWindow(m_cfg.title.empty() ? "Horizon Engine" : m_cfg.title.c_str(),
	                            width, height,
	                            SDL_WINDOW_BORDERLESS | SDL_WINDOW_HIGH_PIXEL_DENSITY |
	                            SDL_WINDOW_HIDDEN | extraFlags);
	if (!m_window)
	{
		HE_LOG_WARN(Core, "Splash: SDL_CreateWindow failed (%s) — starting without it",
		            SDL_GetError());
		return false;
	}
	blackUntilDrawn(m_window, true);   // for as long as it lives: it follows the window it covers

	// Renderer choice is about staying out of the engine's way. On Windows and
	// X11 the software renderer draws straight into a native framebuffer (GDI /
	// XShm) and never touches a graphics API, which is exactly what a panel of
	// flat rectangles wants and what keeps it clear of the GL context the engine
	// is about to create. macOS has no native framebuffer path — asking for
	// software there just routes through a renderer anyway — so it takes the
	// default (Metal), which coexists with the engine's own device fine.
#ifdef __APPLE__
	m_renderer = SDL_CreateRenderer(m_window, nullptr);
#else
	m_renderer = SDL_CreateRenderer(m_window, "software");
	if (!m_renderer) m_renderer = SDL_CreateRenderer(m_window, nullptr);
#endif
	if (!m_renderer)
	{
		HE_LOG_WARN(Core, "Splash: SDL_CreateRenderer failed (%s) — starting without it",
		            SDL_GetError());
		close();
		return false;
	}
	SDL_SetRenderDrawBlendMode(m_renderer, SDL_BLENDMODE_BLEND);

	const char* rname = SDL_GetRendererName(m_renderer);
	m_usedGL = rname && (SDL_strstr(rname, "opengl") || SDL_strstr(rname, "gles"));
	return true;
}

SplashScreen::Decoded SplashScreen::decode(const std::string& path)
{
	Decoded d;
	if (!path.empty()) d.rgba = stbi_load(path.c_str(), &d.w, &d.h, &d.channels, 4);
	return d;
}

SplashScreen::Decoded SplashScreen::decoded()
{
	return m_decoding.valid() ? m_decoding.get() : decode(m_cfg.logoPath);
}

void SplashScreen::preload(const SplashConfig& cfg)
{
	if (wanted(cfg) && !isOpen() && !m_decoding.valid())
		m_decoding = std::async(std::launch::async, [path = cfg.logoPath] { return decode(path); });
}

// The project's picture, kept at full size: placeOver may need it again for
// another size. Flattened onto black here, so everything after it is a plain
// copy with no alpha in the way.
void SplashScreen::loadPicture()
{
	const Decoded d = decoded();
	if (d.rgba)
		if (SDL_Surface* raw = SDL_CreateSurfaceFrom(d.w, d.h, SDL_PIXELFORMAT_RGBA32, d.rgba, d.w * 4))
		{
			if (d.channels != 4) SDL_SetSurfaceBlendMode(raw, SDL_BLENDMODE_NONE);
			m_picture = SDL_CreateSurface(d.w, d.h, SDL_PIXELFORMAT_XRGB8888);
			if (m_picture) SDL_BlitSurface(raw, nullptr, m_picture, nullptr);
			SDL_DestroySurface(raw);
		}
	stbi_image_free(d.rgba);
	if (!m_picture)
		HE_LOG_WARN(Core, "Splash: no picture from '%s' — black with the bar only", m_cfg.logoPath.c_str());
}

// The picture scaled to the window's pixels, once per size: every repaint is then
// a copy (1.3 ms measured at 4K), and the good scaling below costs nothing twice.
void SplashScreen::buildBackground()
{
	if (m_background) { SDL_DestroyTexture(m_background); m_background = nullptr; }
	int w = 0, h = 0;
	if (!SDL_GetCurrentRenderOutputSize(m_renderer, &w, &h) || w <= 0 || h <= 0) return;
	m_builtW = w;
	m_builtH = h;
	m_layout = splashLayout(w, h, m_scale, m_picture ? m_picture->w : 0, m_picture ? m_picture->h : 0);
	if (!m_cfg.subtitle.empty())
	{
		makeFace(m_faceSmall, m_layout.textPx);
		// A line too long for a narrow window gets smaller letters instead of losing its end.
		if (const float wide = textWidth(m_faceSmall, m_cfg.subtitle); wide > m_layout.bar.w)
			makeFace(m_faceSmall, std::floor(m_layout.textPx * m_layout.bar.w / wide));
	}

	SDL_Surface* bg = SDL_CreateSurface(w, h, SDL_PIXELFORMAT_XRGB8888);   // black
	if (!bg) return;
	if (m_picture)
	{
		SDL_Rect part{ static_cast<int>(std::lround(m_layout.crop.x)), static_cast<int>(std::lround(m_layout.crop.y)),
		               std::max(1, static_cast<int>(m_layout.crop.w)), std::max(1, static_cast<int>(m_layout.crop.h)) };
		// Halved until less than twice the size is left: one linear step samples four
		// of the picture's pixels and drops the rest, which reads as grain in a
		// picture much larger than the screen.
		SDL_Surface* from = m_picture;
		while (part.w >= 2 * w && part.h >= 2 * h)
		{
			SDL_Surface* half = SDL_CreateSurface(part.w / 2, part.h / 2, m_picture->format);
			if (!half || !SDL_BlitSurfaceScaled(from, &part, half, nullptr, SDL_SCALEMODE_LINEAR))
			{
				SDL_DestroySurface(half);
				break;
			}
			if (from != m_picture) SDL_DestroySurface(from);
			from = half;
			part = SDL_Rect{ 0, 0, half->w, half->h };
		}
		SDL_BlitSurfaceScaled(from, &part, bg, nullptr, SDL_SCALEMODE_LINEAR);
		if (from != m_picture) SDL_DestroySurface(from);

		// Darker towards the lower edge, so a white bar and white text are readable
		// over a snow field as well.
		const int foot = std::max(1, h / 4);
		for (int y = h - foot; y < h; ++y)
		{
			const float    t    = static_cast<float>(y - (h - foot)) / static_cast<float>(foot);
			const unsigned keep = static_cast<unsigned>(256.0f * (1.0f - 0.62f * t * t));
			auto* row = static_cast<unsigned char*>(bg->pixels) + static_cast<size_t>(y) * bg->pitch;
			for (int x = 0; x < w * 4; ++x) row[x] = static_cast<unsigned char>((row[x] * keep) >> 8);
		}
	}
	m_background = SDL_CreateTextureFromSurface(m_renderer, bg);
	if (m_background) SDL_SetTextureBlendMode(m_background, SDL_BLENDMODE_NONE);
	SDL_DestroySurface(bg);
}

// ── Logo ────────────────────────────────────────────────────────────────────
void SplashScreen::loadLogo()
{
	// HC_Logo.png is a 1024² square with the wordmark floating in the middle of
	// a lot of transparency. Drawn as-is it would be a stamp-sized mark in the
	// centre of a large empty box, so the alpha bounding box is cropped out
	// first and the panel lays out the artwork, not the padding around it.
	if (!m_cfg.logoPath.empty())
	{
		const Decoded d = decoded();
		const int w = d.w, h = d.h;
		unsigned char* const px = d.rgba;
		if (px)
		{
			int x0 = w, y0 = h, x1 = -1, y1 = -1;
			for (int y = 0; y < h; ++y)
				for (int x = 0; x < w; ++x)
					if (px[(static_cast<size_t>(y) * w + x) * 4 + 3] > 8)
					{
						x0 = std::min(x0, x); y0 = std::min(y0, y);
						x1 = std::max(x1, x); y1 = std::max(y1, y);
					}
			if (x1 >= x0 && y1 >= y0)
			{
				const int cw = x1 - x0 + 1, chh = y1 - y0 + 1;
				std::vector<unsigned char> crop(static_cast<size_t>(cw) * chh * 4);
				for (int y = 0; y < chh; ++y)
					std::memcpy(&crop[static_cast<size_t>(y) * cw * 4],
					            &px[((static_cast<size_t>(y + y0) * w) + x0) * 4],
					            static_cast<size_t>(cw) * 4);

				m_logo = SDL_CreateTexture(m_renderer, SDL_PIXELFORMAT_RGBA32,
				                           SDL_TEXTUREACCESS_STATIC, cw, chh);
				if (m_logo)
				{
					SDL_UpdateTexture(m_logo, nullptr, crop.data(), cw * 4);
					SDL_SetTextureBlendMode(m_logo, SDL_BLENDMODE_BLEND);
					SDL_SetTextureScaleMode(m_logo, SDL_SCALEMODE_LINEAR);
					m_logoW = cw;
					m_logoH = chh;
				}
			}
			stbi_image_free(px);
		}
		if (!m_logo)
			HE_LOG_INFO(Core, "Splash: no logo from '%s' — text only",
			            m_cfg.logoPath.c_str());
	}
}

bool SplashScreen::makeFace(Face& face, float pixelSize)
{
	if (face.tex) { SDL_DestroyTexture(face.tex); face.tex = nullptr; }
	// 512² holds ASCII at any size this panel uses with room to spare; stb packs
	// top-down and simply stops if it runs out, which `ok` reports.
	face.baked = bakeDefaultUIFont(pixelSize, 512, 512);
	if (!face.baked.ok || face.baked.pixels.empty()) return false;

	// The bake is single-channel coverage. Expanded to white RGBA once here so
	// every draw is a colour-mod away from any tint.
	std::vector<unsigned char> rgba(static_cast<size_t>(face.baked.atlasW) *
	                                face.baked.atlasH * 4);
	for (size_t i = 0; i < face.baked.pixels.size(); ++i)
	{
		rgba[i * 4 + 0] = 255;
		rgba[i * 4 + 1] = 255;
		rgba[i * 4 + 2] = 255;
		rgba[i * 4 + 3] = face.baked.pixels[i];
	}
	face.tex = SDL_CreateTexture(m_renderer, SDL_PIXELFORMAT_RGBA32,
	                             SDL_TEXTUREACCESS_STATIC,
	                             face.baked.atlasW, face.baked.atlasH);
	if (!face.tex) return false;
	SDL_UpdateTexture(face.tex, nullptr, rgba.data(), face.baked.atlasW * 4);
	SDL_SetTextureBlendMode(face.tex, SDL_BLENDMODE_BLEND);
	SDL_SetTextureScaleMode(face.tex, SDL_SCALEMODE_LINEAR);
	return true;
}

float SplashScreen::textWidth(const Face& face, const std::string& s) const
{
	float w = 0.0f;
	for (size_t i = 0; i < s.size(); )
		if (const BakedGlyph* g = face.baked.glyph(uiUtf8Decode(s, i))) w += g->xadvance;
	return w;
}

float SplashScreen::text(const Face& face, const std::string& s, float x, float y,
                         unsigned char r, unsigned char g, unsigned char b,
                         unsigned char a)
{
	const float w = textWidth(face, s);
	if (!face.tex) return w;

	SDL_SetTextureColorMod(face.tex, r, g, b);
	SDL_SetTextureAlphaMod(face.tex, a);
	float pen = x;
	for (size_t i = 0; i < s.size(); )
	{
		const BakedGlyph* glp = face.baked.glyph(uiUtf8Decode(s, i));
		if (!glp) continue;
		const BakedGlyph& gl = *glp;
		const float gw = gl.x1 - gl.x0;
		const float gh = gl.y1 - gl.y0;
		if (gw > 0.0f && gh > 0.0f)
		{
			// yoff is relative to the BASELINE (stb's bake convention), which is
			// why y is the baseline and not the top of the line.
			const SDL_FRect src{ gl.x0, gl.y0, gw, gh };
			const SDL_FRect dst{ pen + gl.xoff, y + gl.yoff, gw, gh };
			SDL_RenderTexture(m_renderer, face.tex, &src, &dst);
		}
		pen += gl.xadvance;
	}
	SDL_SetTextureAlphaMod(face.tex, 255);
	return w;
}

void SplashScreen::setStatus(const std::string& textLine, float progress, float until)
{
	if (!m_renderer) return;
	const bool newText = m_status != textLine;
	m_status = textLine;
	// A game that reports its own loading has the bar to itself; only the end is ours.
	if (m_gameFrom < 0.0f || progress >= 1.0f)
		if (progress >= 0.0f) m_progress = std::max(m_progress, std::min(progress, 1.0f));
	m_stepFrom = m_progress;
	m_until    = std::clamp(until, m_progress, 1.0f);
	if (newText || m_progress != m_drawnAt) draw();
}

void SplashScreen::pulse(float stepFraction)
{
	if (!m_renderer) return;
	if (m_gameFrom < 0.0f)
		m_progress = stepFraction > 0.0f
			? std::max(m_progress, m_stepFrom + (m_until - m_stepFrom) * std::min(stepFraction, 1.0f))
			: m_progress + (m_until - m_progress) * kPulseShare;
	repaintIfDue();
}

void SplashScreen::setGameProgress(float progress)
{
	if (!m_renderer || !(progress >= 0.0f)) return;   // NaN fails the comparison too
	if (m_gameFrom < 0.0f) m_gameFrom = m_progress;
	m_progress = std::max(m_progress, m_gameFrom + (1.0f - m_gameFrom) * std::min(progress, 1.0f));
	repaintIfDue();
}

void SplashScreen::repaintIfDue()
{
	if (!m_renderer) return;
	follow();
	if (m_progress - m_drawnAt < 0.001f) return;
	if (SDL_GetTicksNS() - m_lastDrawNs < kRepaintNs) return;
	draw();
}

void SplashScreen::draw()
{
	if (!m_renderer) return;

	// PumpEvents, never PollEvent: draining the queue here would swallow the
	// SDL_EVENT_GAMEPAD_ADDED that SDL posts for already-connected pads at init,
	// and Input only ever sees those through the main loop's first PollEvents —
	// so a splash that "handled" events would cost every user their controller.
	const KeepGL keepGL;
	if (m_window)
	{
		SDL_PumpEvents();
		follow();   // the player moved the game's window while events were pumped
	}

	if (m_cfg.style == SplashStyle::Fullscreen) drawPicture();
	else                                        drawPanel();
	m_drawnAt = m_progress;

	// A splash is gone before anyone can take a picture of it, which makes it
	// the one piece of UI you cannot check by looking. HE_SPLASH_DUMP=<file.bmp>
	// writes every frame it draws (…0.bmp, …1.bmp, …) so the layout and each
	// status line can be inspected after the fact. BMP because SDL writes it
	// without an encoder. A test hook, so dev builds only.
#if HE_FEATURE_TEST_HOOKS
	if (const char* dump = SDL_getenv("HE_SPLASH_DUMP"); dump && *dump)
	{
		std::string path = dump;
		const size_t dot = path.find_last_of('.');
		const std::string n = std::to_string(m_dumpIndex++);
		path = (dot == std::string::npos) ? path + n
		                                  : path.substr(0, dot) + n + path.substr(dot);
		saveImage(path);
	}
#else
	(void)m_dumpIndex;   // kept so the class has one layout in both profiles
#endif

	SDL_RenderPresent(m_renderer);
	m_lastDrawNs = SDL_GetTicksNS();
}

bool SplashScreen::saveImage(const std::string& path) const
{
	SDL_Surface* shot = m_renderer ? SDL_RenderReadPixels(m_renderer, nullptr) : nullptr;
	const bool   ok   = shot && SDL_SaveBMP(shot, path.c_str());
	SDL_DestroySurface(shot);
	return ok;
}

void SplashScreen::drawPicture()
{
	if (m_background) SDL_RenderTexture(m_renderer, m_background, nullptr, nullptr);
	else
	{
		SDL_SetRenderDrawColor(m_renderer, 0, 0, 0, 255);
		SDL_RenderClear(m_renderer);
	}
	const SplashLayout::Rect& b = m_layout.bar;
	fillRect(m_renderer, b.x, b.y, b.w, b.h, kPictureTrack);
	fillRect(m_renderer, b.x, b.y, std::round(b.w * m_progress), b.h, kPictureBar);
	if (!m_cfg.subtitle.empty())
		text(m_faceSmall, m_cfg.subtitle, m_layout.textX, m_layout.textBaseline,
		     kPictureBar.r, kPictureBar.g, kPictureBar.b, kPictureBar.a);
}

void SplashScreen::drawPanel()
{
	const float S  = m_scale;
	const float W  = m_cfg.width  * S;
	const float H  = m_cfg.height * S;

	// Background: a vertical gradient in bands. Sixty-four of them across 300
	// points is finer than the eye resolves and cheaper than a texture.
	constexpr int kBands = 64;
	for (int i = 0; i < kBands; ++i)
	{
		const float t = static_cast<float>(i) / (kBands - 1);
		const float y = H * i / kBands;
		fillRect(m_renderer, 0.0f, y, W, H / kBands + 1.0f, lerp(kBgTop, kBgBottom, t));
	}

	// The horizon: a gold-to-amber rule across the top edge, the one piece of
	// the logo's language that survives at 3 pixels tall.
	{
		const float bar = 3.0f * S;
		constexpr int kSteps = 48;
		for (int i = 0; i < kSteps; ++i)
		{
			const float t = static_cast<float>(i) / (kSteps - 1);
			fillRect(m_renderer, W * i / kSteps, 0.0f, W / kSteps + 1.0f, bar,
			         lerp(kGold, kAmber, t));
		}
	}

	// Logo, fitted into its box and centred.
	float cursorY = kLogoTop * S;
	if (m_logo && m_logoW > 0 && m_logoH > 0)
	{
		const float fit = std::min(kLogoMaxW * S / m_logoW, kLogoMaxH * S / m_logoH);
		const float lw  = m_logoW * fit;
		const float lh  = m_logoH * fit;
		const SDL_FRect dst{ (W - lw) * 0.5f, cursorY, lw, lh };
		SDL_RenderTexture(m_renderer, m_logo, nullptr, &dst);
		cursorY += lh + 22.0f * S;
	}

	if (!m_cfg.title.empty())
	{
		const float tw = textWidth(m_faceBig, m_cfg.title);
		cursorY += kTitlePx * S;                       // advance to the baseline
		text(m_faceBig, m_cfg.title, (W - tw) * 0.5f, cursorY,
		     kIvory.r, kIvory.g, kIvory.b, 255);
		cursorY += 8.0f * S;
	}
	if (!m_cfg.subtitle.empty())
	{
		const float sw = textWidth(m_faceSmall, m_cfg.subtitle);
		cursorY += kSmallPx * S;
		text(m_faceSmall, m_cfg.subtitle, (W - sw) * 0.5f, cursorY,
		     kMuted.r, kMuted.g, kMuted.b, 255);
	}

	// ── Status line + progress bar, anchored to the bottom ───────────────────
	const float barY   = H - (kPadding + kBarH) * S;
	const float barX   = kPadding * S;
	const float barW   = W - 2.0f * barX;
	const float barHpx = kBarH * S;

	if (!m_status.empty())
		text(m_faceSmall, m_status, barX, barY - 12.0f * S,
		     kGold.r, kGold.g, kGold.b, 255);

	fillRect(m_renderer, barX, barY, barW, barHpx, kTrack);
	if (m_progress > 0.0f)
	{
		const float fillW = barW * m_progress;
		constexpr int kSteps = 32;
		for (int i = 0; i < kSteps; ++i)
		{
			const float t = static_cast<float>(i) / (kSteps - 1);
			fillRect(m_renderer, barX + fillW * i / kSteps, barY,
			         fillW / kSteps + 1.0f, barHpx, lerp(kAmber, kGold, t));
		}
	}

	// Hairline border last, so nothing paints over it — except along the top,
	// where the gold rule IS the edge and a grey line over it would only mute
	// the one bright thing on the panel.
	{
		const float t = std::max(1.0f, S);
		fillRect(m_renderer, 0.0f,  H - t, W, t, kBorder);
		fillRect(m_renderer, 0.0f,  0.0f,  t, H, kBorder);
		fillRect(m_renderer, W - t, 0.0f,  t, H, kBorder);
	}
}

void SplashScreen::close()
{
	SplashScreen* self = this;
	g_pulseSplash.compare_exchange_strong(self, nullptr);
	if (m_decoding.valid()) stbi_image_free(m_decoding.get().rgba);   // read, and then never opened
	if (m_faceBig.tex)   { SDL_DestroyTexture(m_faceBig.tex);   m_faceBig.tex = nullptr; }
	if (m_faceSmall.tex) { SDL_DestroyTexture(m_faceSmall.tex); m_faceSmall.tex = nullptr; }
	if (m_logo)          { SDL_DestroyTexture(m_logo);          m_logo = nullptr; }
	if (m_background)    { SDL_DestroyTexture(m_background);    m_background = nullptr; }
	if (m_renderer)      { SDL_DestroyRenderer(m_renderer);     m_renderer = nullptr; }
	if (m_picture)       { SDL_DestroySurface(m_picture);       m_picture = nullptr; }
	if (m_offscreen)     { SDL_DestroySurface(m_offscreen);     m_offscreen = nullptr; }
	if (m_window)        { SDL_DestroyWindow(m_window);         m_window = nullptr; }
	if (m_ownsVideo)     { SDL_QuitSubSystem(SDL_INIT_VIDEO);   m_ownsVideo = false; }
	m_progress = m_until = m_stepFrom = 0.0f;
	m_gameFrom = m_drawnAt = -1.0f;
	m_over = nullptr;
	m_status.clear();
}

} // namespace HE
