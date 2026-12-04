#pragma once
// Engine::UI::Cursor (UI.md): the mouse cursor, process-wide. Whose input it is
// (game or UI) is Input::Routing.

namespace Engine::UI::Cursor {

void setVisible(bool visible);
// The last setVisible (true before any).
bool isVisible();
// Whether the pointer was over a widget or an interactive entity UI element (a
// button, or an element with a script) at this frame's hit test;
// false without a world or while the mouse is captured. What stops a menu click
// from also reaching the game.
bool isPointerOverUI();

} // namespace Engine::UI::Cursor
