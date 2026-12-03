#pragma once
#include <Types/Defines.h>
#include "HorizonCodeCompiled.h"
#include <Platform/DynLib.h>
#include <filesystem>
#include <string>
#include <unordered_map>

// ── HorizonCode::CompiledClassTable ──────────────────────────────────────────
// Loads the export-generated HorizonCodeGen.<dylib|dll|so> (beside
// GameLogicLoader, reusing DynLib), resolves its C manifest export
//
//   extern "C" const CompiledClassEntry* HE_HorizonCodeGenClasses(int*, const char**);
//
// checks the baked engineVersion against the running engine's and the baked
// build profile
//
//   extern "C" const char* HE_HorizonCodeGenProfile();   // "dev" / "release"
//
// against the engine's (Thema 211 step 13: no dev classes on a release engine;
// a library without it predates the check and is refused too), and serves
// key → factory lookups to the four hosts (GameInstance, createObject,
// WidgetManager, level scripts). A missing/rejected library is NOT an error —
// every lookup then misses and the graphs run interpreted (per-asset hybrid).
// The library stays loaded for process lifetime; packaged builds never
// hot-reload it.

namespace HorizonCode {

class HE_API CompiledClassTable
{
public:
    // Load + validate the manifest. Returns false (and stays empty) when the
    // file is missing, exports don't resolve, the version or the profile doesn't
    // match — each with its own log line so a misconfiguration is loud.
    // `profile` = the profile the library must have; null = this engine's own
    // (HE::kBuildProfileName of the library this loader is compiled into).
    bool load(const std::filesystem::path& libPath, const std::string& engineVersion,
              const char* profile = nullptr);

    const CompiledClassEntry* find(const std::string& key) const;
    // Instantiate `key`, or a null CompiledPtr when the table has no entry
    // (= the caller's cue to fall back to the interpreter).
    CompiledPtr create(const std::string& key) const;

    bool   loaded() const { return m_lib.isLoaded(); }
    size_t size()   const { return m_entries.size(); }

    // Native classes (HE_NativeClasses, a game library's C++ classes): their rows
    // join the table under `owner`, and leave it with removeNative(owner) before
    // that library unloads. A native class wins over a generated one of the same
    // key — it IS the class, the generated one would be a stale export.
    void addNative(const CompiledClassEntry* entries, int count, const void* owner);
    void removeNative(const void* owner);
    // The library a native key came from; null for a generated class or none.
    const void* nativeOwnerOf(const std::string& key) const
    {
        const auto it = m_nativeOwner.find(key);
        return it == m_nativeOwner.end() ? nullptr : it->second;
    }

private:
    HE::DynLib m_lib;
    // Values point into the dylib's static manifest — valid for process
    // lifetime because the library is never unloaded.
    std::unordered_map<std::string, const CompiledClassEntry*> m_entries;
    // Which native library each native key came from (removeNative).
    std::unordered_map<std::string, const void*> m_nativeOwner;
};

// The process-wide table. The packaged game loads it once at startup; in the
// editor it is never loaded, so every lookup misses and scripts run
// interpreted — the hosts (createObject, WidgetManager, level scripts) consult
// it without any plumbing.
HE_API CompiledClassTable& compiledClasses();

// The platform's artifact filename ("libHorizonCodeGen.dylib" / ".so",
// "HorizonCodeGen.dll") — shared by the exporter (artifact normalization) and
// the game (load probe) so the two can't drift.
HE_API const char* compiledLibraryName();

} // namespace HorizonCode
