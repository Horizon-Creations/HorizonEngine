#pragma once
// Engine::Platform::Notification (docs/engine-api-inventory/Platform.md
// "Notification"): a banner in the system's notification centre. Not a dialog:
// nothing waits for it, and the system decides whether it is shown.
#include <string>

namespace Engine::Platform::Notification {

// True = the system took it, never "somebody read it". False with a warning when
// nothing is bound or both strings are empty. macOS needs the packaged app.
bool show(const std::string& title, const std::string& text);
// False in the editor and on a Linux without notify-send.
bool isAvailable();

} // namespace Engine::Platform::Notification
