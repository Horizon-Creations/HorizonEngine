#pragma once
// Engine::Platform::Process (docs/engine-api-inventory/Platform.md "Process"):
// other programs. run and openUrl need the project's "Run other programs"
// permission; which runs nothing and is ungated.
#include <string>
#include <vector>

namespace Engine::Platform::Process {

// What run() found out. The members are named like the four result pins of the
// Run Program node; Lua and Python get one Engine.Platform.Process.ProcessResult.
struct ProcessResult
{
    bool        ok       = false;   // started and exited with 0
    int         exitCode = -1;
    std::string out;                // standard output
    std::string err;                // standard error
};

// Blocks the frame. `timeoutSeconds` <= 0 is 30 s, not forever.
ProcessResult run(const std::string& exe, const std::vector<std::string>& args = {},
                  float timeoutSeconds = 0.0f);
// The system's handler for the URL (SDL_OpenURL, no shell).
bool openUrl(const std::string& url);
// The full path of a program on PATH; empty when there is none.
std::string which(const std::string& exe);

} // namespace Engine::Platform::Process
