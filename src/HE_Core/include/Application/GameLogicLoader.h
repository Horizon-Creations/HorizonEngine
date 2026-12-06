#pragma once
#include "Types/Defines.h"
#include "Platform/DynLib.h"
#include <filesystem>

namespace HorizonCode { class Runtime; }

namespace HE {

// Loads a game's C++ library (GameLogic.dll/.dylib/.so) and puts its native
// classes into the compiled-class table every host creates classes from
// (Engine/Class.h, HE_NativeClasses). The library links the engine and calls
// Engine:: directly; its classes hear the engine's events like HorizonCode,
// Lua and Python classes do, so there is no entry point of its own to run.
// In a packaged game: load once, never reload. In the editor: reload after a
// build (Build and Reload).
class HE_API GameLogicLoader {
public:
    GameLogicLoader();
    ~GameLogicLoader();

    GameLogicLoader(const GameLogicLoader&)            = delete;
    GameLogicLoader& operator=(const GameLogicLoader&) = delete;

    // Load the library. False if it is not there, does not export
    // HE_NativeClasses, or was built for another native-class ABI.
    bool load(const std::filesystem::path& dllPath);

    // Remove its classes and unload it. Safe to call when nothing is loaded.
    // Instances created from its classes must be gone first.
    void unload();

    // Hot-reload: unload + load in one step. Editor only. False if the new
    // library did not load; the old one is gone either way, which is the honest
    // outcome: its code is what was just replaced on disk. With `runtime`, the
    // live instances of this library's classes in it (the Game Instance's
    // native part included) give up their objects before the unload and get
    // fresh ones from the new library after it (Runtime::releaseCompiled /
    // restoreCompiled), so a running Play goes on.
    bool reload(const std::filesystem::path& dllPath, HorizonCode::Runtime* runtime = nullptr);

    bool isLoaded() const;

private:
    DynLib                m_lib;
    // The uniquely-named hot-copy actually dlopen'ed (see load()); removed on
    // unload. Empty when the original path was loaded directly.
    std::filesystem::path m_loadedCopyPath;
};

} // namespace HE
