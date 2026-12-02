#pragma once
// Engine::UI::Dialog (UI.md): the operating system's own dialogs. Each blocks the
// script until it is answered. No permission gates them (a person answers each
// one); in hidden mode (HE_HIDDEN_WINDOW) a message is only logged and a confirm
// answers false.
// Widget layers (modals, popups) are UI::Widget's.
#include <Engine/EngineTypes.h>
#include <string>

namespace Engine::UI {

HE_ENGINE_ENUM(MessageKind, "UI", Info, Warning, Error)

namespace Dialog {

void showMessage(const std::string& title, const std::string& text, MessageKind kind = MessageKind::Info);
// True for the first button (Return). Empty labels are "OK" and "Cancel".
bool confirm(const std::string& title, const std::string& text,
             const std::string& affirmative = {}, const std::string& negative = {});
// The picked path; "" on cancel. `filter` is "Name:ext1;ext2" or "". The pick
// is granted to the FileSystem functions for the session.
std::string openFile(const std::string& filter = {});
std::string saveFile(const std::string& filter = {});
// Everything inside the folder becomes reachable to the FileSystem functions.
std::string pickFolder();

} // namespace Dialog

} // namespace Engine::UI
