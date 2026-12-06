#pragma once
// Engine::Storage::Prefs (docs/engine-api-inventory/Storage.md "Prefs"): small
// persistent key/value settings (last folder, "don't show again"), not game
// progress (that is SaveGame). One JSON file, Prefs.json, in the game's sandbox.
// Kept in memory: a set does not write. The file is written at most every two
// seconds while something changed, on quit, and on save() (owner answer 80).
// One key holds one value; a getter of another type answers its fallback.
#include <string>

namespace Engine::Storage::Prefs {

std::string string(const std::string& key, const std::string& fallback = "");
float       number(const std::string& key, float fallback = 0.0f);
bool        boolean(const std::string& key, bool fallback = false);
void        setString(const std::string& key, const std::string& value);
void        setNumber(const std::string& key, float value);
void        setBool(const std::string& key, bool value);
bool        has(const std::string& key);
// False when the key was not there.
bool        remove(const std::string& key);
// Every key, the saved player settings included.
void        clear();
// Write pending changes now. False without a sandbox or when the write failed.
bool        save();

} // namespace Engine::Storage::Prefs
