#pragma once
// Engine::Platform::Window (docs/engine-api-inventory/Platform.md "Window"): the
// main window and the second windows an application opens. Sizes are logical
// points. The main window's free functions are here; any window, the main one
// included, is the Window handle (`Window::main().setTitle(t)`).
//
// A second window that closes (its own close button, or close()) fires
// onWindowClosed(window) while it still exists, after the widgets in it are
// gone (Object::onWindowClosed, the On Window Closed node, onWindowClosed in
// Lua/Python). The main window's focus fires onWindowFocusChanged(focused).
// Fullscreen is the player's: Settings::Display::setWindowMode.
#include <Engine/EngineTypes.h>
#include <cstdint>
#include <string>

namespace Engine {

class Widget;

// A window. 0 = none (open() was refused: the editor, a renderer that cannot draw
// into a second window): isValid() false, and every call on it does nothing.
class Window
{
public:
    // The main window's handle. Second windows count up from 1, so this tag can
    // never name one. shortcut: assumes fewer than 2^31 second windows per run.
    static constexpr uint32_t kMain = 0x7FFFFFFFu;

    constexpr Window() = default;
    constexpr Window(uint32_t id) : m_id(id) {}
    constexpr uint32_t id() const { return m_id; }
    constexpr operator uint32_t() const { return m_id; }
    constexpr bool isValid() const { return m_id != 0; }
    constexpr bool isMain() const { return m_id == kMain; }

    // The main window refuses with a warning (end the application: App::quit).
    void close() const;
    void setTitle(const std::string& title) const;
    // Both sides positive, or it is refused with a warning.
    void setSize(Vec2 size) const;
    // (0, 0) when unbound or closed.
    Vec2 size() const;
    // Move the widget into this window and show it; the main window takes it back.
    void show(const ::Engine::Widget& widget) const;

private:
    uint32_t m_id = 0;
};

namespace Platform::Window {

// A second window. A size of 0 or less becomes 640x480.
::Engine::Window open(const std::string& title, Vec2 size);
// The main window (always valid; its calls warn once where no window is bound).
::Engine::Window main();
void minimize();
// false restores.
void setMaximized(bool maximized);
// Silent false where nothing is bound.
bool isMaximized();

namespace Window {
bool isValid(::Engine::Window window);
void close(::Engine::Window window);
void setTitle(::Engine::Window window, const std::string& title);
void setSize(::Engine::Window window, Vec2 size);
Vec2 size(::Engine::Window window);
void show(::Engine::Window window, const ::Engine::Widget& widget);
} // namespace Window

} // namespace Platform::Window

} // namespace Engine
