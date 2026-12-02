#pragma once
// Engine::Platform::Clipboard (docs/engine-api-inventory/Platform.md "Clipboard"):
// the system clipboard as text, the one Ctrl+C/V use in a text field.
#include <string>

namespace Engine::Platform::Clipboard {

// Empty on failure or an empty clipboard (ask hasText() to tell them apart).
std::string text();
// Warns when the system refused.
void setText(const std::string& text);
bool hasText();

} // namespace Engine::Platform::Clipboard
