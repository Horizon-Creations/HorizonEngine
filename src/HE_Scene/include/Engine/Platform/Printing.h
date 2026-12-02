#pragma once
// Engine::Platform::Printing (docs/engine-api-inventory/Platform.md "Printing").
// Writing a PDF is writing a file ("Files outside the project"), printing hands
// a file to another program ("Run other programs"); isAvailable is neither.
#include <string>

namespace Engine::Platform::Printing {

// Text only, Courier 10 pt on A4; characters outside Latin-1 become '?'.
bool toPdf(const std::string& path, const std::string& text, const std::string& title);
// To the default printer (lp). True = handed over, not printed.
bool printFile(const std::string& path);
// False on Windows.
bool isAvailable();

} // namespace Engine::Platform::Printing
