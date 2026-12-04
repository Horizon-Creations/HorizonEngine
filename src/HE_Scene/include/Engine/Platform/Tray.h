#pragma once
// Engine::Platform::Tray (docs/engine-api-inventory/Platform.md "Tray"): an icon
// in the system's tray / menu bar with a menu of the application's entries. The
// packaged application only; the editor logs once. Choosing an entry fires
// onTrayItem(id) with the entry's ID, never its label (Object::onTrayItem, the
// On Tray Item node, onTrayItem in Lua/Python).
#include <string>

namespace Engine::Platform::Tray {

// Shown again: only the tooltip changes.
void show(const std::string& tooltip);
// Also removed at exit.
void hide();
// An empty id is refused; an empty label shows the id.
void addItem(const std::string& id, const std::string& label);
// Keeps the icon.
void clearMenu();

} // namespace Engine::Platform::Tray
