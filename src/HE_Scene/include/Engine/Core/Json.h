#pragma once
// Engine::Core::Json (Core.md): text in, text out. A path is dotted keys with
// [i] indices ("items[2].name"); "" is the whole document. Getters answer the
// fallback on a parse error, a missing path or a wrong type. The with* functions
// return the changed document and leave the input alone (the input itself on
// failure); missing objects are created, arrays never grown.
#include <string>
#include <utility>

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

namespace Engine {

// A JSON document as a value (Core.md "Handles"): the text, with Core::Json's
// functions as members. The with* members answer a new document and leave this
// one alone, so they chain: doc.withNumber("a.b", 1).withString("c", "x").
// Converts to its text wherever a string is taken (a graph's String pin).
class Json
{
public:
    Json() = default;
    Json(std::string text) : m_text(std::move(text)) {}
    const std::string& text() const { return m_text; }
    operator const std::string&() const { return m_text; }
    // No document at all (an unreadable variable answers this), or JSON null.
    bool isNull() const { return m_text.empty() || m_text == "null"; }

    std::string string(const std::string& path, const std::string& fallback = "") const
    { return Core::Json::string(m_text, path, fallback); }
    float number(const std::string& path, float fallback = 0.0f) const
    { return Core::Json::number(m_text, path, fallback); }
    bool boolean(const std::string& path, bool fallback = false) const
    { return Core::Json::boolean(m_text, path, fallback); }
    bool has(const std::string& path) const { return Core::Json::has(m_text, path); }
    int count(const std::string& path) const { return Core::Json::count(m_text, path); }

    Json withString(const std::string& path, const std::string& value) const
    { return Json(Core::Json::withString(m_text, path, value)); }
    Json withNumber(const std::string& path, float value) const
    { return Json(Core::Json::withNumber(m_text, path, value)); }
    Json withBoolean(const std::string& path, bool value) const
    { return Json(Core::Json::withBoolean(m_text, path, value)); }

private:
    std::string m_text;
};

} // namespace Engine
