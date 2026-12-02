#pragma once
// Engine::Core::String (Core.md): strings are UTF-8. Lengths, indices and counts
// are code points, not bytes (byteLength is the byte count); an invalid byte
// counts as one character. Case mapping covers Latin, Greek and Cyrillic.
#include <string>

namespace Engine::Core::String {

int         length(const std::string& s);
int         byteLength(const std::string& s);
bool        equals(const std::string& a, const std::string& b);   // case-sensitive
// `count` characters from `start`, clamped; a negative start eats into count.
std::string substring(const std::string& s, int start, int count);
bool        contains(const std::string& s, const std::string& needle);   // "" is true
int         find(const std::string& s, const std::string& needle);       // -1 when absent
std::string replace(const std::string& s, const std::string& from, const std::string& to); // all
std::string toUpper(const std::string& s);
std::string toLower(const std::string& s);
std::string trim(const std::string& s);
bool        startsWith(const std::string& s, const std::string& prefix);
bool        endsWith(const std::string& s, const std::string& suffix);
float       toNumber(const std::string& s);   // 0 when it is not a number

} // namespace Engine::Core::String
