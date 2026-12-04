#pragma once
// ── The public engine API's shared building blocks (Thema 360) ───────────────
// Engine::<Module>::<Submodule> is what game code calls, from C++, HorizonCode,
// Lua and Python alike (docs/engine-api-inventory). HE:: stays engine-internal.
//
// No HE_API anywhere under Engine/: HorizonScene is built with
// WINDOWS_EXPORT_ALL_SYMBOLS, so its functions are exported already, and HE_API
// (HorizonCore's) would mark them dllimport there.
#include <glm/glm.hpp>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace Engine {

using Vec2  = glm::vec2;
using Vec3  = glm::vec3;
using Vec4  = glm::vec4;
using Color = glm::vec4;

namespace detail {

// One engine enum, described once: its name, the module path it lives under
// ("Rendering.DLSS") and its entries in value order. HE_ENGINE_ENUM builds it
// from the enum's own declaration, so the C++ enum, the TypeRegistry entry the
// graph editor draws (engine:<path>.<Name>) and the Lua/Python tables
// (Engine.<path>.<Name>.<Entry>) cannot drift apart.
struct EnumDesc
{
    std::string              name;
    std::string              path;      // module path, '.'-separated
    std::vector<std::string> entries;   // entry i has value i (1 << i for flags)
    // The TypeRegistry key: "engine:Rendering.DLSS.DLSSUpscalingMode". A member,
    // not computed, so a pin can hold its c_str() for the program's lifetime.
    std::string              key;
    // Bit flags (Net::AntiCheat::AntiCheatResponse): written by hand with explicit
    // values, since HE_ENGINE_ENUM numbers 0, 1, 2.
    bool                     flags = false;

    int valueOf(size_t i) const { return flags ? 1 << i : static_cast<int>(i); }

    EnumDesc(const char* n, const char* p, std::string_view list)
        : name(n), path(p), key(std::string("engine:") + p + "." + n)
    {
        // `list` is the stringised entry list of HE_ENGINE_ENUM: "A, B, C".
        std::string cur;
        for (char c : list)
        {
            if (c == ',') { entries.push_back(cur); cur.clear(); }
            else if (c != ' ' && c != '\t' && c != '\n') cur += c;
        }
        if (!cur.empty()) entries.push_back(cur);
    }
};

} // namespace detail

// Declares `enum class Name : int { entries… }` (values 0, 1, 2… in order, no
// explicit values) and `enumDesc(Name)`, found by argument-dependent lookup.
#define HE_ENGINE_ENUM(Name, ModulePath, ...)                                              \
    enum class Name : int { __VA_ARGS__ };                                                 \
    inline const ::Engine::detail::EnumDesc& enumDesc(Name)                                \
    {                                                                                      \
        static const ::Engine::detail::EnumDesc d(#Name, ModulePath, #__VA_ARGS__);        \
        return d;                                                                          \
    }

// The entry's name ("Quality"), or "" for a value outside the enum.
template <typename E>
const std::string& enumName(E value)
{
    static const std::string kNone;
    const auto& d = enumDesc(E{});
    for (size_t i = 0; i < d.entries.size(); ++i)
        if (d.valueOf(i) == static_cast<int>(value)) return d.entries[i];
    return kNone;
}

// The value whose name is `name`; false when there is none.
template <typename E>
bool enumFromName(std::string_view name, E& out)
{
    const auto& d = enumDesc(E{});
    for (size_t i = 0; i < d.entries.size(); ++i)
        if (d.entries[i] == name) { out = static_cast<E>(d.valueOf(i)); return true; }
    return false;
}

} // namespace Engine
