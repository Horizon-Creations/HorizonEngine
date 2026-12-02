#pragma once
// Engine::Storage::FileSystem (docs/engine-api-inventory/Storage.md "FileSystem"):
// files in the game's sandbox. A relative path is under the sandbox root; an
// absolute one only with the project's Files permission or when the player picked
// it in a dialog. Savegames belong in SaveGame, settings in Prefs.
//
// A watched path that appears, vanishes or changes fires onFileChanged(path)
// (Object::onFileChanged, the On File Changed node, onFileChanged in Lua/Python),
// with the path spelled as watch() was called. Nobody polls.
#include <cstdint>
#include <string>
#include <vector>

namespace Engine {

// A running watch. 0 = it never started (bad path, too many watches): isValid() false.
class FileWatch
{
public:
    constexpr FileWatch() = default;
    constexpr FileWatch(uint32_t id) : m_id(id) {}
    constexpr uint32_t id() const { return m_id; }
    constexpr operator uint32_t() const { return m_id; }
    constexpr bool isValid() const { return m_id != 0; }
    void stop() const;

private:
    uint32_t m_id = 0;
};

namespace Storage::FileSystem {

// Creates the parent directories and overwrites.
bool writeText(const std::string& path, const std::string& text);
// Empty on failure (indistinguishable from an empty file: ask exists()).
std::string readText(const std::string& path);
// Files and directories.
bool exists(const std::string& path);
// Regular files only.
bool remove(const std::string& path);
// True when it already existed.
bool makeDirectory(const std::string& path);
bool isDirectory(const std::string& path);
// Bytes; -1 for a directory or on failure. A double: a float counts bytes exactly
// only up to 16 MiB.
double size(const std::string& path);
// Seconds since the Unix epoch (Core::DateTime::now's clock); -1 on failure.
double modifiedTime(const std::string& path);
// The sorted child names, one level. "" = the sandbox root.
std::vector<std::string> list(const std::string& directory);
// Also moves; works for directories.
bool rename(const std::string& from, const std::string& to);
// Files only, never overwrites.
bool copy(const std::string& from, const std::string& to);
// A file, or a directory one level deep. At most 32 at once.
::Engine::FileWatch watch(const std::string& path);

namespace FileWatch {
bool isValid(::Engine::FileWatch watch);
void stop(::Engine::FileWatch watch);
} // namespace FileWatch

} // namespace Storage::FileSystem

} // namespace Engine
