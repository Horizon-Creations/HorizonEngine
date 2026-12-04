#pragma once
// Engine::Core::Log: a script's lines in the editor Console and HorizonEngine.log
// (docs/engine-api-inventory/Core.md). One function per level, no level enum.
#include <string>

namespace Engine::Core::Log {

void info(const std::string& message);
void warning(const std::string& message);
void error(const std::string& message);

} // namespace Engine::Core::Log
