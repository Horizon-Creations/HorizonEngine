#pragma once
// Engine::Platform::Menu (docs/engine-api-inventory/Platform.md "Menu"): the
// application's menu bar, built by clear() + add(). Windows and Linux draw it
// along the top of the window, macOS puts it in the system bar. Choosing an
// entry or pressing its shortcut fires onMenuItem(id) (Object::onMenuItem, the
// On Menu Item node, onMenuItem in Lua/Python).
#include <string>

namespace Engine::Platform::Menu {

// The same id twice is one menu.
void add(const std::string& id, const std::string& label);
// `shortcut` like "Ctrl+Shift+S" (Ctrl is Command on macOS), empty = none; a
// chord the engine cannot express is dropped with a warning.
void addItem(const std::string& menu, const std::string& id, const std::string& label,
             const std::string& shortcut = "");
void addSeparator(const std::string& menu);
void clear();
// By the ENTRY's id. A disabled entry's shortcut does nothing either.
void setItemEnabled(const std::string& id, bool enabled);
// Choosing an entry does not toggle its mark: the handler does.
void setItemChecked(const std::string& id, bool checked);
// False for an unknown id.
bool isItemEnabled(const std::string& id);
bool isItemChecked(const std::string& id);

} // namespace Engine::Platform::Menu
