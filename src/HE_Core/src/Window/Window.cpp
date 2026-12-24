#include "Window/Window.h"
#include "UIWidget/UIWindowFrame.h"   // UIWindowHit — the hit test speaks it
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <limits>
#include <SDL3/SDL.h>
#include "Diagnostics/Log.h"
#include "Platform/BuildProfile.h"   // HE_FEATURE_TEST_HOOKS: the HE_HIDDEN_WINDOW family
#include <stdexcept>

#ifdef _WIN32
#  include <windows.h>   // blackUntilDrawn
#endif

namespace HE
{
namespace
{
    // ── The OpenGL versions a window will accept, best first ──────────────────
    // Asking for one fixed version and dying when the driver cannot give it is
    // the difference between "runs everywhere" and "runs on my machine": Mesa's
    // llvmpipe caps below 4.6, older Intel iGPUs on Windows report 4.4/4.5, and
    // VM GL stacks often stop at 3.3–4.1. Descending costs a few lines and
    // nothing at runtime, because everything above 4.1 is already gated where it
    // is used — GI checks GLAD_GL_VERSION_4_3 and turns itself off, and the UI
    // and material shaders are #version 410 core.
    struct GlVersion { int major; int minor; };

#ifdef __APPLE__
    // macOS caps OpenGL at 4.1 Core and requires a forward-compatible context,
    // so there is nothing to descend through. (A game/app on macOS runs on Metal
    // anyway; this path is for the odd GL-forced run.)
    constexpr GlVersion kGlVersions[] = { { 4, 1 } };
#else
    constexpr GlVersion kGlVersions[] = { { 4, 6 }, { 4, 5 }, { 4, 3 }, { 4, 1 } };
#endif

    // Every attribute the GL path needs, for one version. Called once before the
    // window is created (the pixel format is chosen there) and again per attempt,
    // because SDL_GL_CreateContext reads these at call time.
    void setGlAttributes(const GlVersion& v)
    {
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, v.major);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, v.minor);
#ifdef __APPLE__
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
#endif
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
        SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
        SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    }

#ifdef _WIN32
    // The window's own procedure while blackProc sits in front of it, and whether it is on.
    constexpr const wchar_t* kNextProc = L"HorizonEngine.BlackUntilDrawn.Next";
    constexpr const wchar_t* kBlackOn  = L"HorizonEngine.BlackUntilDrawn.On";

    LRESULT CALLBACK blackProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
    {
        const auto next = reinterpret_cast<WNDPROC>(GetPropW(hwnd, kNextProc));
        if (msg == WM_ERASEBKGND && GetPropW(hwnd, kBlackOn))
        {
            // Into the device context of the message: it covers what came up and nothing else.
            RECT r{};
            GetClientRect(hwnd, &r);
            FillRect(reinterpret_cast<HDC>(wp), &r, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
            return 1;
        }
        if (msg == WM_NCDESTROY) { RemovePropW(hwnd, kBlackOn); RemovePropW(hwnd, kNextProc); }
        return next ? CallWindowProcW(next, hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
    }
#endif
} // namespace

    void blackUntilDrawnHwnd(void* handle, bool on)
    {
#ifdef _WIN32
        const HWND hwnd = static_cast<HWND>(handle);
        if (!hwnd) return;
        const auto next = GetPropW(hwnd, kNextProc);
        if (on)
        {
            if (!next)
            {
                SetPropW(hwnd, kNextProc, reinterpret_cast<HANDLE>(GetWindowLongPtrW(hwnd, GWLP_WNDPROC)));
                SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&blackProc));
            }
            SetPropW(hwnd, kBlackOn, reinterpret_cast<HANDLE>(1));
        }
        else if (next)
        {
            RemovePropW(hwnd, kBlackOn);
            // Out of the chain, unless somebody has put a procedure of his own in front of this
            // one since: he calls it, so it stays and hands everything on.
            if (GetWindowLongPtrW(hwnd, GWLP_WNDPROC) == reinterpret_cast<LONG_PTR>(&blackProc))
            {
                SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(next));
                RemovePropW(hwnd, kNextProc);
            }
        }
#else
        (void)handle; (void)on;
#endif
    }

    void blackUntilDrawn(SDL_Window* window, bool on)
    {
        // Null for a window that has none: another system, SDL's dummy driver.
        if (window)
            blackUntilDrawnHwnd(SDL_GetPointerProperty(SDL_GetWindowProperties(window),
                                                       SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr), on);
    }

    void Window::SetBlackUntilDrawn(bool on) { blackUntilDrawn(m_window, on); }

    bool hiddenWindowFromEnv(const char* hiddenWindow, const char* exitAfterFrames,
                             const char* dumpPath)
    {
        // Explicit wins, both ways: "0" is how a frame-budget run is made
        // visible on purpose, when somebody does want to watch it.
        if (hiddenWindow && *hiddenWindow)
            return !(hiddenWindow[0] == '0' && hiddenWindow[1] == '\0');
        // Same reading as the frame budget itself: a number that is not zero.
        // "0" there means "no budget", and so no reason to hide.
        if (exitAfterFrames && *exitAfterFrames &&
            std::strtoull(exitAfterFrames, nullptr, 10) != 0)
            return true;
        return dumpPath && *dumpPath;
    }

    bool hiddenWindowRequested()
    {
#if !HE_FEATURE_TEST_HOOKS
        // A release build has no headless mode: a player's environment must not
        // be able to hide the game's window.
        return false;
#else
        static const bool kHidden = []
        {
            const char* hw = std::getenv("HE_HIDDEN_WINDOW");
            const char* ex = std::getenv("HE_EXIT_AFTER_FRAMES");
            const char* dp = std::getenv("HE_DUMP_PATH");
            const bool hidden = hiddenWindowFromEnv(hw, ex, dp);
            // Which of the three decided it: a run that is unexpectedly hidden
            // (or unexpectedly on screen) is answered by one line in the log.
            if (hidden)
                HE_LOG_INFO(Window, "Hidden mode on (%s) — no window, splash, Dock icon or "
                                    "message box will be shown",
                            (hw && *hw) ? "HE_HIDDEN_WINDOW"
                            : (ex && *ex && std::strtoull(ex, nullptr, 10) != 0)
                                ? "HE_EXIT_AFTER_FRAMES" : "HE_DUMP_PATH");
            else if (hw && *hw)
                HE_LOG_INFO(Window, "%s", "Hidden mode off (HE_HIDDEN_WINDOW=0)");
            return hidden;
        }();
        return kHidden;
#endif
    }

    uint64_t backgroundFrameIntervalFromEnv(const char* backgroundFps,
                                            const char* exitAfterFrames,
                                            const char* dumpPath,
                                            const char* captureFrame)
    {
        // Runs that exist to produce pictures come first: they are hidden by
        // design and still need every frame they asked for.
        if (exitAfterFrames && *exitAfterFrames &&
            std::strtoull(exitAfterFrames, nullptr, 10) != 0)
            return 0;
        if (dumpPath && *dumpPath) return 0;
        if (captureFrame && *captureFrame &&
            std::strtoull(captureFrame, nullptr, 10) != 0)
            return 0;

        double fps = kDefaultBackgroundFps;
        if (backgroundFps && *backgroundFps)
        {
            char* end = nullptr;
            const double v = std::strtod(backgroundFps, &end);
            // "0" is the off switch; garbage or a negative rate is not a
            // request for anything, so it keeps the default. A rate so small
            // that the interval does not fit a uint64 is no request either: the
            // cast below would be undefined.
            if (end != backgroundFps && v == 0.0) return 0;
            if (end != backgroundFps && v > 0.0 &&
                1.0e9 / v < static_cast<double>(std::numeric_limits<uint64_t>::max()))
                fps = v;
        }
        return static_cast<uint64_t>(1.0e9 / fps);
    }

    uint64_t backgroundFrameInterval()
    {
#if !HE_FEATURE_TEST_HOOKS
        // No overrides in a release build, so always the default throttle.
        return backgroundFrameIntervalFromEnv(nullptr, nullptr, nullptr, nullptr);
#else
        static const uint64_t kInterval = []
        {
            const char* bg = std::getenv("HE_BACKGROUND_FPS");
            const char* ex = std::getenv("HE_EXIT_AFTER_FRAMES");
            const char* dp = std::getenv("HE_DUMP_PATH");
            const char* cf = std::getenv("HE_CAPTURE_FRAME");
            const uint64_t ns = backgroundFrameIntervalFromEnv(bg, ex, dp, cf);
            // Only the exceptions are worth a line: a run that renders at full
            // speed in the background has to say why, the default does not.
            if (ns == 0)
                HE_LOG_INFO(Window, "Background throttle off (%s) — a hidden, occluded or "
                                    "minimised window keeps full frames",
                            (ex && *ex && std::strtoull(ex, nullptr, 10) != 0)
                                ? "HE_EXIT_AFTER_FRAMES"
                            : (dp && *dp) ? "HE_DUMP_PATH"
                            : (cf && *cf && std::strtoull(cf, nullptr, 10) != 0)
                                ? "HE_CAPTURE_FRAME" : "HE_BACKGROUND_FPS=0");
            return ns;
        }();
        return kInterval;
#endif
    }

    uint64_t backgroundThrottleDelayNs(uint64_t intervalNs, bool inBackground,
                                       bool profilerRecording, uint64_t elapsedNs)
    {
        if (intervalNs == 0 || !inBackground || profilerRecording) return 0;
        return elapsedNs < intervalNs ? intervalNs - elapsedNs : 0;
    }

    Window::Window(const WindowProps& props, bool isPrimary)
    {
        m_isPrimary = isPrimary;
        // A throwing constructor never runs the destructor, so a half-built
        // window (and the primary's SDL_Init) would be left behind.
        try { Init(props); }
        catch (...) { Shutdown(); throw; }
    }
    Window::~Window()                        { Shutdown(); }

    void Window::Init(const WindowProps& requested)
    {
        WindowProps props = requested;
        m_width  = props.width;
        m_height = props.height;
        m_api    = props.api;

        if (m_isPrimary)
        {
            if (!SDL_Init(SDL_INIT_VIDEO))
            {
                // These throws travel up to a message box and a hard exit, so the
                // reason has to reach the log before the process is gone.
                HE_LOG_CRIT(Window, "SDL_Init(VIDEO) failed: %s", SDL_GetError());
                throw std::runtime_error("SDL_Init failed: " + std::string(SDL_GetError()));
            }
            HE_LOG_INFO(Window, "SDL %d.%d.%d initialised, video driver '%s'",
                        SDL_VERSIONNUM_MAJOR(SDL_GetVersion()),
                        SDL_VERSIONNUM_MINOR(SDL_GetVersion()),
                        SDL_VERSIONNUM_MICRO(SDL_GetVersion()),
                        SDL_GetCurrentVideoDriver() ? SDL_GetCurrentVideoDriver() : "?");
        }

        // Choose SDL window flags and set GL attributes only for OpenGL
        SDL_WindowFlags flags = SDL_WINDOW_RESIZABLE;
        // Hidden mode covers every window, the secondary ones an application
        // opens included. SDL defers maximise, fullscreen and raise on a hidden
        // window (pending_flags) instead of showing it, so nothing later in the
        // run can bring it up except Show(), which refuses below.
        if (props.startHidden || hiddenWindowRequested()) flags |= SDL_WINDOW_HIDDEN;
        switch (props.api)
        {
        case RendererBackend::OpenGL:
            // Best version first; the context loop below descends if the driver
            // refuses it (see kGlVersions).
            setGlAttributes(kGlVersions[0]);
            // High-DPI: render at the display's true pixel density (Retina) so the
            // drawable isn't upscaled by the OS (otherwise the whole UI is blurry).
            // GL/Metal/Vulkan size their drawable from SDL_GetWindowSizeInPixels;
            // D3D uses the logical size (GetWidth/Height) so it is left unchanged.
            flags |= SDL_WINDOW_OPENGL | SDL_WINDOW_HIGH_PIXEL_DENSITY;
            break;
        case RendererBackend::Vulkan:
            flags |= SDL_WINDOW_VULKAN | SDL_WINDOW_HIGH_PIXEL_DENSITY;
            break;
        case RendererBackend::Metal:
            flags |= SDL_WINDOW_METAL | SDL_WINDOW_HIGH_PIXEL_DENSITY;
            break;
        case RendererBackend::D3D11:
        case RendererBackend::D3D12:
            // Plain window — D3D creates its own swap chain via HWND
            break;
        case RendererBackend::Software:
            // A plain window and nothing else: no context, no drawable, no
            // driver. The software backend blits into the window's own SDL
            // surface, which is exactly what a window without a graphics API
            // already has. Deliberately NOT high-density: the surface a CPU
            // rasterizer fills is the logical one, and asking for four times
            // the pixels would quadruple the work for a blit that is then
            // downscaled again.
            //
            // On Windows and X11 that saving does not exist and must not be
            // faked: the window coordinates ARE pixels there, so the content
            // scale below really does hand the rasterizer four times the work
            // at 200%. The alternative is a window half the size it should be,
            // which is a bug, not a saving.
            break;
        }

        // ── The requested size is in DIPs, SDL wants window coordinates ──────
        // "1280x720" in a project's settings is a size the author saw on their
        // screen, not a count of pixels. SDL takes window coordinates, and what
        // those ARE differs by platform (docs/README-highdpi.md): points on
        // macOS and Wayland, where the system scaling is already baked in and
        // the content scale reads 1.0 — but physical PIXELS on Windows and X11,
        // where the scaling only shows up as a content scale of 1.5 or 2.0. So
        // the same 1280x720 gives a window half as wide on a Windows laptop at
        // 200% as on any Mac, and every canvas scale mode faithfully lays out
        // into that too-small window. Multiplying by the content scale is a
        // no-op on the platforms that need none and the whole fix on the two
        // that do.
        // SDL is up, so the displays can be asked: the owner may swap in a
        // remembered rectangle now (WindowProps::resolveRect).
        if (m_isPrimary && props.resolveRect) props.resolveRect(props);

        const float contentScale = m_isPrimary
            ? SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay()) : 1.0f;
        uint32_t createW = props.width, createH = props.height;
        if (contentScale > 1.0f && !props.restoreRect)
        {
            createW = static_cast<uint32_t>(props.width  * contentScale + 0.5f);
            createH = static_cast<uint32_t>(props.height * contentScale + 0.5f);
            // A size that fit the screen at 100% must still fit it at 200%:
            // without this a 1600x900 default becomes 3200x1800 and hangs off
            // a 2560x1440 panel, which reads as a broken app, not as a scaled
            // one. Usable bounds, so the taskbar keeps its strip.
            SDL_Rect usable{};
            if (SDL_GetDisplayUsableBounds(SDL_GetPrimaryDisplay(), &usable) &&
                usable.w > 0 && usable.h > 0)
            {
                createW = std::min(createW, static_cast<uint32_t>(usable.w));
                createH = std::min(createH, static_cast<uint32_t>(usable.h));
            }
            HE_LOG_INFO(Window, "Display content scale %.2f — requested %ux%u scaled to %ux%u",
                        static_cast<double>(contentScale), props.width, props.height,
                        createW, createH);
        }

        m_window = SDL_CreateWindow(
            props.title.c_str(),
            static_cast<int>(createW),
            static_cast<int>(createH),
            flags);
        if (!m_window)
        {
            HE_LOG_CRIT(Window, "SDL_CreateWindow('%s', %ux%u, flags 0x%llx) failed: %s",
                        props.title.c_str(), createW, createH,
                        static_cast<unsigned long long>(flags), SDL_GetError());
            throw std::runtime_error("SDL_CreateWindow failed: " + std::string(SDL_GetError()));
        }
        // Before anything can change its size. Off again in Application::Run.
        if (m_isPrimary) SetBlackUntilDrawn(true);

        if (props.restoreRect)
        {
            if (props.restorePosition) SDL_SetWindowPosition(m_window, props.x, props.y);
            else                       SDL_SetWindowPosition(m_window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
            // Still hidden here (the splash is up), so the maximized frame is
            // there when the window first appears instead of animating open.
            if (props.startMaximized) SDL_MaximizeWindow(m_window);
        }

        // m_width/m_height are the logical (points) size — asked for above, but
        // read back rather than assumed: the scaling and the clamp both changed
        // it, and a window manager may have had a further opinion. The drawable
        // size only equals it when HiDPI is off, so seed that from SDL too.
        ReadBackSize();
        // The logical-vs-pixel pair is the first thing to check for "everything is
        // blurry" or "the viewport is half the window" reports; the display scale
        // beside it is the first thing to check for "everything is tiny", which is
        // the same report one platform further along.
        const SDL_DisplayID display = SDL_GetDisplayForWindow(m_window);
        HE_LOG_INFO(Window, "%s window created: %ux%u logical, %ux%u pixels, display scale %.2f, "
                            "backend %d, vsync %s, display '%s'",
                    m_isPrimary ? "Primary" : "Secondary", m_width, m_height,
                    m_pixelWidth, m_pixelHeight,
                    static_cast<double>(SDL_GetWindowDisplayScale(m_window)),
                    static_cast<int>(props.api),
                    props.vsync ? "on" : "off",
                    SDL_GetDisplayName(display) ? SDL_GetDisplayName(display) : "?");

        if (props.api == RendererBackend::OpenGL)
        {
            // Descend through kGlVersions until one context sticks. Every rung
            // but the last logs a warning rather than dying: a machine that can
            // only do 4.5 should run with GI off, not refuse to start.
            for (const GlVersion& v : kGlVersions)
            {
                setGlAttributes(v);
                m_glContext = SDL_GL_CreateContext(m_window);
                if (m_glContext) break;
                HE_LOG_WARN(Window, "SDL_GL_CreateContext(GL %d.%d core) failed: %s — trying a "
                                    "lower version", v.major, v.minor, SDL_GetError());
            }
            if (!m_glContext)
            {
                // Every rung refused: the driver has no core profile we can use.
                // The list is the essential half of the report.
                HE_LOG_CRIT(Window, "SDL_GL_CreateContext failed for every requested version "
                                    "(GL %d.%d down to %d.%d core): %s",
                            kGlVersions[0].major, kGlVersions[0].minor,
                            kGlVersions[std::size(kGlVersions) - 1].major,
                            kGlVersions[std::size(kGlVersions) - 1].minor,
                            SDL_GetError());
                throw std::runtime_error("SDL_GL_CreateContext failed: " + std::string(SDL_GetError()));
            }
            // A window that is never shown has no display to wait for: on macOS the
            // vsynced swap of a hidden window blocks forever after the first frame.
            const int swapInterval = (props.vsync && !hiddenWindowRequested()) ? 1 : 0;
            if (!SDL_GL_SetSwapInterval(swapInterval))
                HE_LOG_WARN(Window, "SDL_GL_SetSwapInterval(%d) failed: %s — the driver is "
                                    "overriding vsync", swapInterval, SDL_GetError());
            {
                int major = 0, minor = 0;
                SDL_GL_GetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, &major);
                SDL_GL_GetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, &minor);
                HE_LOG_INFO(Window, "OpenGL context created: %d.%d core", major, minor);
            }
        }
    }

    void Window::ReadBackSize()
    {
        int lw = 0, lh = 0, pw = 0, ph = 0;
        SDL_GetWindowSize(m_window, &lw, &lh);
        SDL_GetWindowSizeInPixels(m_window, &pw, &ph);
        if (lw > 0) m_width  = static_cast<uint32_t>(lw);
        if (lh > 0) m_height = static_cast<uint32_t>(lh);
        m_pixelWidth  = pw > 0 ? static_cast<uint32_t>(pw) : m_width;
        m_pixelHeight = ph > 0 ? static_cast<uint32_t>(ph) : m_height;
    }

    void Window::InitGamepads()
    {
        // Separate subsystem init, warn-only: gamepads are optional, video
        // is not, and a headless/CI environment that can do one may not be
        // able to do the other. Failure here just means no controllers.
        if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD))
            HE_LOG_WARN(Window, "SDL_InitSubSystem(GAMEPAD) failed: %s — controllers disabled",
                        SDL_GetError());
    }

    void Window::Shutdown()
    {
        if (m_window)
            HE_LOG_INFO(Window, "%s window destroyed", m_isPrimary ? "Primary" : "Secondary");
        if (m_glContext) { SDL_GL_DestroyContext(static_cast<SDL_GLContext>(m_glContext)); m_glContext = nullptr; }
        if (m_window)    { SDL_DestroyWindow(m_window); m_window = nullptr; }
        if (m_isPrimary) SDL_Quit();
    }

    void Window::PollEvents()
    {
        m_eventsLastPoll = 0;
        SDL_Event event;
        while (SDL_PollEvent(&event))
        {
            ++m_eventsLastPoll;
            if (event.type == SDL_EVENT_QUIT)
                m_shouldClose = true;
            if (event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED &&
                event.window.windowID == SDL_GetWindowID(m_window))
                m_shouldClose = true;

            // Keep the cached size current after a user resize — without this the getters
            // kept returning the creation size forever. SDL3 splits the notification in two
            // events that differ on HiDPI, so they must not be mixed up: RESIZED carries the
            // logical size in points, PIXEL_SIZE_CHANGED the drawable size in pixels (2x the
            // points on a Retina display). GetWidth/GetHeight have always meant the points
            // size (what SDL_CreateWindow / SetSize were given), so only RESIZED feeds them;
            // the pixel event feeds GetPixelWidth/GetPixelHeight.
            // Both are only cached when positive: a minimise reports 0x0 on some platforms
            // and consumers divide by these (aspect ratio, swapchain extent).
            if ((event.type == SDL_EVENT_WINDOW_RESIZED ||
                 event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) &&
                event.window.windowID == SDL_GetWindowID(m_window) &&
                event.window.data1 > 0 && event.window.data2 > 0)
            {
                const uint32_t w = static_cast<uint32_t>(event.window.data1);
                const uint32_t h = static_cast<uint32_t>(event.window.data2);
                if (event.type == SDL_EVENT_WINDOW_RESIZED) { m_width      = w; m_height      = h; }
                else                                        { m_pixelWidth = w; m_pixelHeight = h; }
            }

            if (m_eventCallback) m_eventCallback(event);
        }
    }

    void Window::WaitForEvent(int timeoutMs)
    {
        // Null event pointer = wait for something to arrive but leave it queued,
        // so the caller's PollEvents() still dispatches it normally. Returns
        // false on timeout, which is not an error here: the caller wakes up on a
        // heartbeat either way.
        SDL_WaitEventTimeout(nullptr, timeoutMs);
    }

    void Window::SwapBuffers()
    {
        if (m_api == RendererBackend::OpenGL)
            SDL_GL_SwapWindow(m_window);
        // D3D/Vulkan present is called by the backend inside Render()
    }

    void Window::SetTitle(const std::string& title)
    {
        if (m_window) SDL_SetWindowTitle(m_window, title.c_str());
    }

    void Window::SetSize(uint32_t width, uint32_t height)
    {
        if (m_window)
        {
            SDL_SetWindowSize(m_window, static_cast<int>(width), static_cast<int>(height));
            m_width  = width;
            m_height = height;
            // Pull the matching drawable size right away instead of waiting for the
            // SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED that follows, so the two caches never
            // disagree within the same frame. If the platform applies the resize
            // asynchronously the event still corrects it.
            int pw = 0, ph = 0;
            SDL_GetWindowSizeInPixels(m_window, &pw, &ph);
            if (pw > 0 && ph > 0)
            {
                m_pixelWidth  = static_cast<uint32_t>(pw);
                m_pixelHeight = static_cast<uint32_t>(ph);
            }
        }
    }

    void Window::SetVSync(bool enabled)
    {
        if (m_api == RendererBackend::OpenGL && m_window && m_glContext)
        {
            SDL_GL_MakeCurrent(m_window, static_cast<SDL_GLContext>(m_glContext));
            // Same reason as at creation: never vsync a window that stays hidden.
            SDL_GL_SetSwapInterval((enabled && !hiddenWindowRequested()) ? 1 : 0);
        }
    }

    void Window::SetFullscreen(bool fullscreen)
    {
        if (m_window) SDL_SetWindowFullscreen(m_window, fullscreen);
    }

    namespace
    {
        // SDL lists a mode in points with a pixel density; the player picks pixels.
        Window::DisplayModeInfo pixelsOf(const SDL_DisplayMode& m)
        {
            return { static_cast<int>(m.w * m.pixel_density + 0.5f),
                     static_cast<int>(m.h * m.pixel_density + 0.5f), m.refresh_rate };
        }
    } // namespace

    std::vector<Window::DisplayModeInfo> Window::GetFullscreenModes() const
    {
        std::vector<DisplayModeInfo> out;
        if (!m_window) return out;
        int n = 0;
        SDL_DisplayMode** modes = SDL_GetFullscreenDisplayModes(SDL_GetDisplayForWindow(m_window), &n);
        if (!modes) return out;
        for (int i = 0; i < n; ++i) out.push_back(pixelsOf(*modes[i]));
        SDL_free(modes);
        return out;
    }

    bool Window::SetFullscreenMode(int width, int height, float refreshRate)
    {
        if (!m_window) return false;
        if (width <= 0) return SDL_SetWindowFullscreenMode(m_window, nullptr);
        int n = 0;
        SDL_DisplayMode** modes = SDL_GetFullscreenDisplayModes(SDL_GetDisplayForWindow(m_window), &n);
        if (!modes) return false;
        bool ok = false;
        for (int i = 0; i < n && !ok; ++i)
        {
            const DisplayModeInfo p = pixelsOf(*modes[i]);
            if (p.width == width && p.height == height && std::fabs(p.refreshRate - refreshRate) < 0.01f)
                ok = SDL_SetWindowFullscreenMode(m_window, modes[i]);
        }
        SDL_free(modes);
        return ok;
    }

    void Window::SetBorderless(bool borderless)
    {
        if (m_window) SDL_SetWindowBordered(m_window, !borderless);
    }

    void Window::Minimize()
    {
        if (m_window) SDL_MinimizeWindow(m_window);
    }

    void Window::Maximize()
    {
        if (m_window) SDL_MaximizeWindow(m_window);
    }

    void Window::Restore()
    {
        if (m_window) SDL_RestoreWindow(m_window);
    }

    bool Window::IsMaximized() const
    {
        // Asked of SDL every time rather than tracked: the person at the keyboard
        // maximises windows too, by double-clicking the bar or hitting the OS's
        // own chord, and none of that comes through here.
        return m_window && (SDL_GetWindowFlags(m_window) & SDL_WINDOW_MAXIMIZED) != 0;
    }

    bool Window::IsInBackground() const
    {
        constexpr SDL_WindowFlags kUnseen =
            SDL_WINDOW_HIDDEN | SDL_WINDOW_OCCLUDED | SDL_WINDOW_MINIMIZED;
        return m_window && (SDL_GetWindowFlags(m_window) & kUnseen) != 0;
    }

    // UIWindowHit is SDL_HitTestResult with names of its own — the callback
    // below is a cast, and these are what keeps that true. Written out one by
    // one rather than as "first and last match", because a value swapped in the
    // middle is exactly the mistake that would otherwise survive.
    static_assert((int)UIWindowHit::Normal            == SDL_HITTEST_NORMAL);
    static_assert((int)UIWindowHit::Drag              == SDL_HITTEST_DRAGGABLE);
    static_assert((int)UIWindowHit::ResizeTopLeft     == SDL_HITTEST_RESIZE_TOPLEFT);
    static_assert((int)UIWindowHit::ResizeTop         == SDL_HITTEST_RESIZE_TOP);
    static_assert((int)UIWindowHit::ResizeTopRight    == SDL_HITTEST_RESIZE_TOPRIGHT);
    static_assert((int)UIWindowHit::ResizeRight       == SDL_HITTEST_RESIZE_RIGHT);
    static_assert((int)UIWindowHit::ResizeBottomRight == SDL_HITTEST_RESIZE_BOTTOMRIGHT);
    static_assert((int)UIWindowHit::ResizeBottom      == SDL_HITTEST_RESIZE_BOTTOM);
    static_assert((int)UIWindowHit::ResizeBottomLeft  == SDL_HITTEST_RESIZE_BOTTOMLEFT);
    static_assert((int)UIWindowHit::ResizeLeft        == SDL_HITTEST_RESIZE_LEFT);

    void Window::SetHitTest(HitTestCallback cb)
    {
        m_hitTest = std::move(cb);
        if (!m_window) return;
        if (!m_hitTest) { SDL_SetWindowHitTest(m_window, nullptr, nullptr); return; }
        SDL_SetWindowHitTest(m_window,
            [](SDL_Window*, const SDL_Point* area, void* data) -> SDL_HitTestResult
            {
                auto* self = static_cast<Window*>(data);
                if (!self || !self->m_hitTest || !area) return SDL_HITTEST_NORMAL;
                return (SDL_HitTestResult)(int)self->m_hitTest(area->x, area->y);
            },
            this);
    }

    void Window::Show()
    {
        if (!m_window || hiddenWindowRequested()) return;
        SDL_ShowWindow(m_window);
        // Raise as well as show: the splash it was hidden behind was
        // always-on-top, and on macOS the newly shown window does not
        // necessarily come forward on its own.
        SDL_RaiseWindow(m_window);
    }

    void Window::ShowBehind(SDL_Window* front)
    {
        if (!m_window || !front || hiddenWindowRequested()) return;
        // Owned: the system keeps `front` above this window whatever happens to the
        // two, and lets other programs cover both. Before the show, or this window
        // would come up in front for one picture.
        if (!SDL_SetWindowParent(front, m_window))
            HE_LOG_WARN(Window, "SDL_SetWindowParent failed: %s — the loading picture may be covered by the "
                                "window behind it", SDL_GetError());
        const char* const was = SDL_GetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN);
        const std::string before = was ? was : "";
        SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");
        SDL_ShowWindow(m_window);
        if (was) SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, before.c_str());
        else     SDL_ResetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN);
        // A fullscreen window takes its size only now that it is shown. Read it here
        // and not at the first PollEvents, so the renderer that comes next builds its
        // targets once.
        SDL_SyncWindow(m_window);
        ReadBackSize();
        HE_LOG_INFO(Window, "Primary window shown behind the loading picture: %ux%u logical, %ux%u pixels",
                    m_width, m_height, m_pixelWidth, m_pixelHeight);
    }

    bool        Window::ShouldClose()   const { return m_shouldClose; }
    uint32_t    Window::GetWindowId()    const { return m_window ? SDL_GetWindowID(m_window) : 0; }
    uint32_t    Window::GetWidth()       const { return m_width; }
    uint32_t    Window::GetHeight()      const { return m_height; }
    uint32_t    Window::GetPixelWidth()  const { return m_pixelWidth; }
    uint32_t    Window::GetPixelHeight() const { return m_pixelHeight; }
    SDL_Window* Window::GetNativeWindow()const { return m_window; }
    void*       Window::GetGLContext()   const { return m_glContext; }
}
