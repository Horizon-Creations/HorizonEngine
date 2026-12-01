#pragma once
// Engine::Core::Json (Core.md): text in, text out. A path is dotted keys with
// [i] indices ("items[2].name"); "" is the whole document. Getters answer the
// fallback on a parse error, a missing path or a wrong type. The with* functions
// return the changed document and leave the input alone (the input itself on
// failure); missing objects are created, arrays never grown.
#include <string>

namespace Engine::Core::Json {

std::string string(const std::string& text, const std::string& path, const std::string& fallback);
float       number(const std::string& text, const std::string& path, float fallback);
bool        boolean(const std::string& text, const std::string& path, bool fallback);
bool        has(const std::string& text, const std::string& path);     // true for null too
int         count(const std::string& text, const std::string& path);   // array length, else 0

std::string withString(const std::string& text, const std::string& path, const std::string& value);
std::string withNumber(const std::string& text, const std::string& path, float value);
std::string withBoolean(const std::string& text, const std::string& path, bool value);

} // namespace Engine::Core::Json
