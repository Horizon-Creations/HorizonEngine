#pragma once
#include "Types/Defines.h"
#include "Types/Enums.h"
#include <string>
#include <cstdint>
#include <functional>
#include <vector>
#include <SDL3/SDL_events.h>

struct SDL_Window;

namespace HE
{
    // Declared, not included: UIWindowFrame.h drags the whole widget model in,
    // and a window only ever passes this value through. Scoped enums with a
    // fixed underlying type are complete enough to be forward declared.
    enum class UIWindowHit : uint8_t;

    struct WindowProps
    {
        std::string     title  = "HorizonEngine";
        uint32_t        width  = 1280;
        uint32_t        height = 720;
        bool            vsync  = true;
        WindowMode      mode   = WindowMode::Windowed;
        // Set by Application::Run based on the chosen backend.
        // Window::Init uses this to set the correct SDL window flags
        // and to skip GL context creation for D3D / Vulkan.
        RendererBackend api    = RendererBackend::OpenGL;
        // Create the window without showing it, so the caller decides when it
        // first appears. Used by the startup splash: the primary window exists
        // (the renderer needs a surface to initialise against) for a full second
        // before there is anything drawn in it, and an empty black rectangle in
        // front of the splash is precisely what the splash is there to avoid.
        // Application::Run shows it: under the loading picture at once (it is
        // covered), behind the panel once OnInit returns.
        bool            startHidden = false;
        // mode Fullscreen in this display mode, exclusively (the player's saved
        // resolution), in pixels; width 0 = the desktop's. See SetFullscreenMode.
        int             fullscreenWidth = 0, fullscreenHeight = 0;
        float           fullscreenRefreshRate = 0.0f;
        // A remembered window rectangle (the editor's). width/height are then
        // SDL window coordinates taken as they are — NOT DIPs, so the content
        // scale and the usable-bounds clamp are skipped — and x/y place the
        // window once it exists. startMaximized maximizes it before it is shown.
        bool            restoreRect    = false;
        bool            restorePosition = false;
        int             x = 0, y = 0;
        bool            startMaximized = false;
        // Called by the primary window once SDL_Init has run (the displays are
        // unknown before that) and before the window is created, so the owner
        // can fill in the four fields above from a saved rectangle checked
        // against the displays that exist now.
        std::function<void(WindowProps&)> resolveRect;
    };

    // ── Hidden mode: a run nobody is watching ─────────────────────────────
    // A test, a screenshot script or a smoke run starts the real application,
    // and until now that meant a real window on somebody's screen for as long
    // as the run took, plus (on macOS) a Dock icon and the keyboard focus taken
    // away from whatever they were typing into. startHidden above is not that:
    // it is the splash's "show it once it is ready", and Run() shows the window
    // the moment OnInit returns.
    //
    // Hidden mode is the other thing. The window is still CREATED — the
    // renderer needs a surface, and "does it start" is exactly what these runs
    // check — but it is never shown. No splash, no ImGui windows of its own, no
    // message box waiting for a click that never comes, no activation.
    //
    // HE_HIDDEN_WINDOW decides when it is set ("0" forces a visible window,
    // anything else hides it). Otherwise a run with HE_EXIT_AFTER_FRAMES or
    // HE_DUMP_PATH is hidden: both mean "run by a script", and neither was ever
    // meant to be looked at while it ran.
    //
    // The pure half takes the three values, so a test can ask it without
    // touching its own environment; the other half reads the environment once
    // and remembers the answer for the life of the process.
    HE_API bool hiddenWindowFromEnv(const char* hiddenWindow,
                                    const char* exitAfterFrames,
                                    const char* dumpPath);
    HE_API bool hiddenWindowRequested();

    // ── Background throttle: a window nobody can see ──────────────────────
    // A hidden, occluded or minimised window is not held to the display's
    // refresh (a hidden one measured 72–77 FPS with vsync on), so until now it
    // rendered every frame in full. One forgotten hidden editor took 35–54 % of
    // the GPU from the window the person was actually looking at (perf audit
    // B1, docs/perf-audit/step2-rendering-deep-dive-2026-09-27.md §1.5). Such a
    // window now runs at a low rate instead: the loop keeps ticking (network,
    // timers, an MCP client), it just stops drawing 70 pictures a second that
    // nobody sees.
    //
    // Hidden mode alone is exactly that case, so HE_HIDDEN_WINDOW is NOT an
    // exemption. Runs that exist to produce pictures are: a frame budget
    // (HE_EXIT_AFTER_FRAMES≠0, same reading as the budget itself), a dump
    // (HE_DUMP_PATH) or a capture (HE_CAPTURE_FRAME≠0) keeps full frames.
    // HE_BACKGROUND_FPS sets the rate: unset, empty or unreadable is the
    // default, "0" switches the throttle off, any other positive number is the
    // rate. The default fits the fixed-step budget (1/60 s × 5 steps = 83 ms),
    // so a minimised game's simulation does not fall behind the clock.
    constexpr double kDefaultBackgroundFps = 15.0;

    // The minimum length of a background frame in nanoseconds, 0 = unthrottled.
    // Pure, like hiddenWindowFromEnv; the other half reads the environment once.
    HE_API uint64_t backgroundFrameIntervalFromEnv(const char* backgroundFps,
                                                   const char* exitAfterFrames,
                                                   const char* dumpPath,
                                                   const char* captureFrame);
    HE_API uint64_t backgroundFrameInterval();
    // How long the loop still has to sleep after a frame that took elapsedNs.
    // Nothing for a window someone can see, for an unthrottled run, and while
    // the profiler records (it wants the true uncapped cost, as for MaxFps).
    HE_API uint64_t backgroundThrottleDelayNs(uint64_t intervalNs, bool inBackground,
                                              bool profilerRecording, uint64_t elapsedNs);

    // Windows shows white in every part of a window that nothing has been drawn into: when it
    // appears, and in each strip a change of size uncovers (going fullscreen, all of it).
    // With `on` those parts are filled black the moment they come up. SDL does that for the
    // first one of the whole process only, and its hint for "always" cannot be taken back
    // for a window that exists, where a border dragged later would flash. Nothing to do on
    // the other systems: SDL's view on macOS is black by itself, X11 paints no background at
    // all, and Wayland shows no window before its first picture.
    HE_API void blackUntilDrawn(SDL_Window* window, bool on);
    // The same for a bare HWND, for a test with a window that can never be on a screen.
    HE_API void blackUntilDrawnHwnd(void* hwnd, bool on);

    class HE_API Window
    {
    public:
        // isPrimary=true  → Window calls SDL_Init / SDL_Quit and owns the event queue
        // isPrimary=false → Secondary window; SDL is assumed to already be initialised
        explicit Window(const WindowProps& props = {}, bool isPrimary = true);
        ~Window();

        Window(const Window&)            = delete;
        Window& operator=(const Window&) = delete;

        void PollEvents();
        void SwapBuffers();

        // How many SDL events the last PollEvents() actually handled. An
        // event-driven application (docs/he-apps-plan.md A2) redraws when this
        // is non-zero and sleeps when it is not, which is the whole difference
        // between an idle app costing nothing and one costing a core.
        uint32_t    EventsLastPoll() const { return m_eventsLastPoll; }
        // Block until an event arrives or the timeout expires. The event is
        // LEFT in the queue (SDL takes a null event pointer for exactly this),
        // so the PollEvents() that follows still sees and dispatches it.
        static void WaitForEvent(int timeoutMs);

        void        SetTitle(const std::string& title);
        void        SetSize(uint32_t width, uint32_t height);
        void        SetVSync(bool enabled);
        void        SetFullscreen(bool fullscreen);
        void        SetBorderless(bool borderless);

        // ── Exclusive fullscreen (the player's resolution, Engine::Settings::Display) ──
        // The display modes of the display the window is on, in pixels, as SDL lists
        // them (largest first). SetFullscreenMode picks the one with exactly that
        // size and rate for fullscreen — exclusive, the display switches to it;
        // width 0 goes back to desktop fullscreen (the window's own size). False,
        // and nothing changed, for a mode the display does not have.
        struct DisplayModeInfo { int width = 0; int height = 0; float refreshRate = 0.0f; };
        std::vector<DisplayModeInfo> GetFullscreenModes() const;
        bool        SetFullscreenMode(int width, int height, float refreshRate);

        // ── The other two title-bar buttons (plan F3) ───────────────────────
        // A window without a system frame draws its own three buttons, and two
        // of them had nothing to call. These are that: minimise puts it in the
        // dock or the taskbar, maximise fills the work area, restore puts it
        // back where it was.
        //
        // Maximise and restore are two calls rather than one toggle because SDL
        // has two, and because a title bar is not the only caller: a graph that
        // says "start maximised" means it, whatever the window is doing now.
        // Whether it IS maximised is the question that turns them into a
        // toggle, and it is asked of the platform rather than remembered here —
        // a person can maximise a window by double-clicking its bar, and a
        // cached bool would then be wrong until the next click.
        void        Minimize();
        void        Maximize();
        void        Restore();
        bool        IsMaximized() const;
        // Hidden, occluded (fully covered, macOS reports it) or minimised: in
        // no state to show a frame to anybody. Asked of SDL, like IsMaximized.
        bool        IsInBackground() const;

        // ── The frame a borderless window has to answer for (plan F3) ───────
        // Without a system title bar the OS still asks, on every mouse move,
        // which part of the window a point belongs to: the caption it can be
        // dragged by, an edge it can be resized at, or ordinary content. This
        // installs that answer; a null callback takes it away again.
        //
        // The point handed to the callback is in WINDOW POINTS, which on a
        // Retina display is not what the UI lays out in — the caller converts.
        // Called from inside the event pump on every motion, so it must not
        // allocate, log, or take a lock.
        using HitTestCallback = std::function<UIWindowHit(int x, int y)>;
        void        SetHitTest(HitTestCallback cb);
        // Reveal a window created with WindowProps::startHidden, and put it in
        // front — the splash it was hiding behind was always-on-top.
        void        Show();
        // The same, but UNDER `front` (the loading picture) and without taking the
        // focus from it. `front` becomes a window of this one's: it stays above it,
        // and closes before it.
        void        ShowBehind(SDL_Window* front);

        // Nothing has been drawn into this window yet: keep it black (see
        // blackUntilDrawn). On from its creation, off once the start is over.
        void        SetBlackUntilDrawn(bool on);

        // Look for controllers. Its own call because it takes 0.2 s on Windows, which
        // the primary window's owner spends behind the splash and not before it. SDL
        // announces the pads that are already connected in the event queue.
        void        InitGamepads();

        bool        ShouldClose() const;
        // Veto a close request that PollEvents() already registered this frame.
        // Lets the application defer an OS-level quit (X / Cmd+Q / SDL_EVENT_QUIT)
        // until the user resolves a prompt (e.g. unsaved-changes confirmation).
        void        CancelClose()       { m_shouldClose = false; }
        // The other way round: the same as the user closing it.
        void        RequestClose()      { m_shouldClose = true; }
        bool        IsPrimary()   const { return m_isPrimary; }
        // The graphics API this window was CREATED for — the SDL flags follow
        // from it and cannot be changed afterwards. A secondary window has to
        // agree with the primary here: the one renderer that draws into both
        // asks the window for a GL context or a Metal layer, and a window
        // created without the matching flag has neither.
        RendererBackend GetApi()  const { return m_api; }
        uint32_t    GetWindowId() const;
        // Logical size in points — what SDL_CreateWindow / SetSize were given.
        // Kept current by PollEvents (SDL_EVENT_WINDOW_RESIZED).
        uint32_t    GetWidth()    const;
        uint32_t    GetHeight()   const;
        // Drawable size in pixels. Equals the points size unless the window was created
        // with SDL_WINDOW_HIGH_PIXEL_DENSITY (GL/Metal/Vulkan) and runs on a HiDPI display,
        // where it is the points size times the display scale.
        // Kept current by PollEvents (SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED).
        uint32_t    GetPixelWidth()  const;
        uint32_t    GetPixelHeight() const;
        SDL_Window* GetNativeWindow() const;
        void*       GetGLContext()    const;

        // Set by Application so every SDL_Event is forwarded for input processing.
        using EventCallback = std::function<void(const SDL_Event&)>;
        void SetEventCallback(EventCallback cb) { m_eventCallback = std::move(cb); }

    private:
        void Init(const WindowProps& props);
        void Shutdown();
        // The cached sizes from SDL, for when no resize event has been polled yet.
        void ReadBackSize();

        SDL_Window*     m_window        = nullptr;
        void*           m_glContext     = nullptr;
        bool            m_shouldClose   = false;
        bool            m_isPrimary     = true;
        uint32_t        m_width         = 0;   // points
        uint32_t        m_height        = 0;   // points
        uint32_t        m_pixelWidth    = 0;   // pixels (HiDPI-scaled points)
        uint32_t        m_pixelHeight   = 0;   // pixels (HiDPI-scaled points)
        uint32_t        m_eventsLastPoll = 0;  // events handled by the last PollEvents()
        RendererBackend m_api           = RendererBackend::OpenGL;
        EventCallback   m_eventCallback;
        HitTestCallback m_hitTest;
    };
}
