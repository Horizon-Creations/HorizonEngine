#include <Types/TypeRegistry.h>
#include "Diagnostics/HardwareInfo.h"   // HardwareProperty names for the built-in enum
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <ContentManager/HAsset.h>
#include <Diagnostics/Logger.h>
#include <nlohmann/json.hpp>
#include <algorithm>
#include <filesystem>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace HE {

using json = nlohmann::json;
using HorizonCode::PinType;
using HorizonCode::Value;

// ─── Def lookups ─────────────────────────────────────────────────────────────

void noteRename(std::vector<std::string>& formerNames,
                const std::string& oldName, const std::string& newName)
{
    if (oldName.empty() || oldName == newName) return;
    formerNames.erase(std::remove(formerNames.begin(), formerNames.end(), newName),
                      formerNames.end());
    if (std::find(formerNames.begin(), formerNames.end(), oldName) == formerNames.end())
        formerNames.push_back(oldName);
}

namespace {

bool hasAlias(const std::vector<std::string>& formerNames, const std::string& n)
{
    return std::find(formerNames.begin(), formerNames.end(), n) != formerNames.end();
}

} // namespace

const EnumEntry* EnumDef::findEntry(const std::string& n) const
{
    for (const EnumEntry& e : entries) if (e.name == n) return &e;
    // No live entry has this name, so no alias match below can steal one.
    if (n.empty()) return nullptr;
    for (const EnumEntry& e : entries) if (hasAlias(e.formerNames, n)) return &e;
    return nullptr;
}
const EnumEntry* EnumDef::findValue(int v) const
{
    for (const EnumEntry& e : entries) if (e.value == v) return &e;
    return nullptr;
}
bool EnumDef::isLiveName(const std::string& n) const
{
    for (const EnumEntry& e : entries) if (e.name == n) return true;
    return false;
}
const StructField* StructDef::findField(const std::string& n) const
{
    for (const StructField& f : fields) if (f.name == n) return &f;
    if (n.empty()) return nullptr;
    for (const StructField& f : fields) if (hasAlias(f.formerNames, n)) return &f;
    return nullptr;
}
bool StructDef::isLiveName(const std::string& n) const
{
    for (const StructField& f : fields) if (f.name == n) return true;
    return false;
}
std::string StructDef::storedKey(const StructField& f,
                                 const std::function<bool(const std::string&)>& has) const
{
    if (has(f.name)) return f.name;
    // Newest first: data written after the latest rename beats an older copy.
    // An alias counts only if it resolves to THIS field: not a live name, and
    // not claimed by an earlier field too — otherwise two fields would both
    // read the one stored value (findField settles it, first in order).
    for (auto it = f.formerNames.rbegin(); it != f.formerNames.rend(); ++it)
        if (!it->empty() && findField(*it) == &f && has(*it)) return *it;
    return {};
}

namespace {

template <class Rows>
void noteRowRename(Rows& rows, size_t index, const std::string& oldName)
{
    if (index >= rows.size() || oldName.empty() || oldName == rows[index].name) return;
    noteRename(rows[index].formerNames, oldName, rows[index].name);
    for (size_t j = 0; j < rows.size(); ++j)
    {
        if (j == index) continue;
        auto& fn = rows[j].formerNames;
        fn.erase(std::remove(fn.begin(), fn.end(), oldName), fn.end());
    }
}

} // namespace

void noteFieldRename(StructDef& def, size_t index, const std::string& oldName)
{
    noteRowRename(def.fields, index, oldName);
}
void noteEntryRename(EnumDef& def, size_t index, const std::string& oldName)
{
    noteRowRename(def.entries, index, oldName);
}

// ─── Registry storage ────────────────────────────────────────────────────────

namespace {

// The engine's own enums (kQualityLevelEnum / kQualitySettingEnum): there from the
// first call, back after clear(), and not writable by a project. Their values are
// part of the contract with HE::QualityLevel / HE::QualitySetting
// (Project/QualitySettings.h) — a graph that saved "Medium" saved 1.
EnumDef builtinQualityLevel()
{
    EnumDef d;
    d.name      = "QualityLevel";
    d.assetPath = kQualityLevelEnum;
    d.entries   = { { "Low", 0, {} }, { "Medium", 1, {} }, { "High", 2, {} },
                    { "Ultra", 3, {} }, { "Custom", 4, {} } };
    return d;
}

EnumDef builtinQualitySetting()
{
    EnumDef d;
    d.name      = "QualitySetting";
    d.assetPath = kQualitySettingEnum;
    d.entries   = { { "Overall", 0, {} },          { "Shadows", 1, {} },
                    { "AntiAliasing", 2, {} },     { "RenderResolution", 3, {} },
                    { "AmbientOcclusion", 4, {} }, { "Reflections", 5, {} },
                    { "GlobalIllumination", 6, {} }, { "RayTracedReflections", 7, {} },
                    { "Textures", 8, {} },         { "Materials", 9, {} } };
    return d;
}

EnumDef builtinHardwareProperty()
{
    EnumDef d;
    d.name      = "HardwareProperty";
    d.assetPath = kHardwarePropertyEnum;
    for (int i = 0; i < static_cast<int>(HardwareProperty::Count); ++i)
        d.entries.push_back({ hardwarePropertyName(i), i, {} });
    return d;
}

// Physics.Contact: what a collision enter hands a hit handler (Thema 360,
// Engine::Physics::Contact mirrors it in C++). A struct pin, so a graph breaks it.
StructDef builtinPhysicsContact()
{
    StructDef d;
    d.name      = "Contact";
    d.assetPath = kPhysicsContactStruct;
    for (const char* f : { "point", "normal", "relativeVelocity" })
    {
        StructField field;
        field.name = f;
        field.type = HorizonCode::PinType::Vec3;
        field.defaultValue = HorizonCode::Value::ofVec3(glm::vec3(0.0f));
        d.fields.push_back(std::move(field));
    }
    return d;
}

// Settings.Display.DisplayResolution: one display mode, what availableResolutions
// lists and setResolution takes.
StructDef builtinDisplayResolution()
{
    StructDef d;
    d.name      = "DisplayResolution";
    d.assetPath = kDisplayResolutionStruct;
    for (const auto& [name, type] : { std::pair{ "width", HorizonCode::PinType::Int },
                                      std::pair{ "height", HorizonCode::PinType::Int },
                                      std::pair{ "refreshRate", HorizonCode::PinType::Float } })
    {
        StructField field;
        field.name = name;
        field.type = type;
        field.defaultValue = type == HorizonCode::PinType::Int ? HorizonCode::Value::ofInt(0)
                                                               : HorizonCode::Value::ofFloat(0.0f);
        d.fields.push_back(std::move(field));
    }
    return d;
}

// World.Streaming.StreamingCell: what cellAt answers and isLoaded takes.
StructDef builtinStreamingCell()
{
    StructDef d;
    d.name      = "StreamingCell";
    d.assetPath = kStreamingCellStruct;
    for (const auto& [name, type] : { std::pair{ "x", HorizonCode::PinType::Int },
                                      std::pair{ "z", HorizonCode::PinType::Int },
                                      std::pair{ "exists", HorizonCode::PinType::Bool } })
    {
        StructField field;
        field.name = name;
        field.type = type;
        field.defaultValue = type == HorizonCode::PinType::Int ? HorizonCode::Value::ofInt(0)
                                                               : HorizonCode::Value::ofBool(false);
        d.fields.push_back(std::move(field));
    }
    return d;
}

} // namespace

struct TypeRegistry::Impl
{
    mutable std::mutex mutex;
    std::unordered_map<std::string, EnumDef>   enums;    // key = assetPath
    std::unordered_map<std::string, StructDef> structs;  // key = assetPath
    uint64_t generation = 0;                             // bumped by every write
    // The public API's enums (Engine::…, HE_ENGINE_ENUM), added by HorizonScene
    // when it builds its registry: HorizonCore cannot see their headers.
    std::vector<EnumDef> engineEnums;

    Impl() { seedBuiltins(); }
    // Caller holds the lock (or is the constructor).
    void seedBuiltins()
    {
        for (EnumDef d : { builtinQualityLevel(), builtinQualitySetting(), builtinHardwareProperty() })
            enums[d.assetPath] = std::move(d);
        for (const EnumDef& d : engineEnums) enums[d.assetPath] = d;
        for (StructDef d : { builtinPhysicsContact(), builtinDisplayResolution(), builtinStreamingCell() }) structs[d.assetPath] = std::move(d);
    }
};

bool TypeRegistry::isBuiltin(const std::string& assetPath)
{
    return assetPath.rfind(kBuiltinTypePrefix, 0) == 0;
}

TypeRegistry& TypeRegistry::instance()
{
    static TypeRegistry r;
    return r;
}

TypeRegistry::Impl& TypeRegistry::impl() const
{
    static Impl i;
    return i;
}

void TypeRegistry::registerEnum(EnumDef def)
{
    if (isBuiltin(def.assetPath)) return;   // the engine's own, never replaced by a project's
    Impl& im = impl();
    std::lock_guard<std::mutex> lk(im.mutex);
    im.enums[def.assetPath] = std::move(def);
    ++im.generation;
}

void TypeRegistry::registerEngineEnum(EnumDef def)
{
    if (!isBuiltin(def.assetPath)) return;  // only the engine's own keys come through here
    Impl& im = impl();
    std::lock_guard<std::mutex> lk(im.mutex);
    bool known = false;
    for (EnumDef& d : im.engineEnums)
        if (d.assetPath == def.assetPath) { d = def; known = true; }
    if (!known) im.engineEnums.push_back(def);
    im.enums[def.assetPath] = std::move(def);
    ++im.generation;
}

void TypeRegistry::registerStruct(StructDef def)
{
    if (isBuiltin(def.assetPath)) return;
    Impl& im = impl();
    std::lock_guard<std::mutex> lk(im.mutex);
    im.structs[def.assetPath] = std::move(def);
    ++im.generation;
}

void TypeRegistry::removeType(const std::string& assetPath)
{
    if (isBuiltin(assetPath)) return;       // not an asset: there is nothing to delete
    Impl& im = impl();
    std::lock_guard<std::mutex> lk(im.mutex);
    im.enums.erase(assetPath);
    im.structs.erase(assetPath);
    ++im.generation;
}

void TypeRegistry::clear()
{
    Impl& im = impl();
    std::lock_guard<std::mutex> lk(im.mutex);
    im.enums.clear();
    im.structs.clear();
    im.seedBuiltins();   // a project switch drops the project's types, not the engine's
    ++im.generation;
}

uint64_t TypeRegistry::generation() const
{
    Impl& im = impl();
    std::lock_guard<std::mutex> lk(im.mutex);
    return im.generation;
}

bool TypeRegistry::getEnum(const std::string& assetPath, EnumDef& out) const
{
    Impl& im = impl();
    std::lock_guard<std::mutex> lk(im.mutex);
    auto it = im.enums.find(assetPath);
    if (it == im.enums.end()) return false;
    out = it->second;
    return true;
}

bool TypeRegistry::getStruct(const std::string& assetPath, StructDef& out) const
{
    Impl& im = impl();
    std::lock_guard<std::mutex> lk(im.mutex);
    auto it = im.structs.find(assetPath);
    if (it == im.structs.end()) return false;
    out = it->second;
    return true;
}

bool TypeRegistry::hasEnum(const std::string& assetPath) const
{
    Impl& im = impl();
    std::lock_guard<std::mutex> lk(im.mutex);
    return im.enums.count(assetPath) != 0;
}

bool TypeRegistry::hasStruct(const std::string& assetPath) const
{
    Impl& im = impl();
    std::lock_guard<std::mutex> lk(im.mutex);
    return im.structs.count(assetPath) != 0;
}

std::vector<EnumDef> TypeRegistry::enums() const
{
    Impl& im = impl();
    std::vector<EnumDef> out;
    {
        std::lock_guard<std::mutex> lk(im.mutex);
        out.reserve(im.enums.size());
        for (const auto& [_, d] : im.enums) out.push_back(d);
    }
    std::sort(out.begin(), out.end(),
        [](const EnumDef& a, const EnumDef& b){ return a.name < b.name; });
    return out;
}

std::vector<StructDef> TypeRegistry::structs() const
{
    Impl& im = impl();
    std::vector<StructDef> out;
    {
        std::lock_guard<std::mutex> lk(im.mutex);
        out.reserve(im.structs.size());
        for (const auto& [_, d] : im.structs) out.push_back(d);
    }
    std::sort(out.begin(), out.end(),
        [](const StructDef& a, const StructDef& b){ return a.name < b.name; });
    return out;
}

bool TypeRegistry::nameCollides(const std::string& name, const std::string& assetPath) const
{
    Impl& im = impl();
    std::lock_guard<std::mutex> lk(im.mutex);
    for (const auto& [path, d] : im.enums)
        if (d.name == name && path != assetPath) return true;
    for (const auto& [path, d] : im.structs)
        if (d.name == name && path != assetPath) return true;
    return false;
}

bool TypeRegistry::structWouldCycle(const StructDef& def) const
{
    // DFS over struct-typed field references, treating `def` as the (possibly
    // updated) definition of def.assetPath. Cycle = we re-enter a path already
    // on the stack.
    Impl& im = impl();
    std::lock_guard<std::mutex> lk(im.mutex);

    std::unordered_set<std::string> onStack, done;
    // Iterative DFS with explicit stack of (path, resolved def pointer).
    struct Frame { std::string path; const StructDef* d; size_t next; };
    auto resolve = [&](const std::string& path) -> const StructDef* {
        if (path == def.assetPath) return &def;  // the incoming (edited) def wins
        auto it = im.structs.find(path);
        return it != im.structs.end() ? &it->second : nullptr;
    };
    std::vector<Frame> stack{ { def.assetPath, &def, 0 } };
    onStack.insert(def.assetPath);
    while (!stack.empty())
    {
        Frame& f = stack.back();
        bool descended = false;
        while (f.next < f.d->fields.size())
        {
            const StructField& fl = f.d->fields[f.next++];
            if (fl.type != PinType::Struct || fl.typeName.empty()) continue;
            if (onStack.count(fl.typeName)) return true;          // back edge
            if (done.count(fl.typeName)) continue;
            if (const StructDef* child = resolve(fl.typeName))
            {
                onStack.insert(fl.typeName);
                stack.push_back({ fl.typeName, child, 0 });
                descended = true;
                break;
            }
        }
        if (!descended && f.next >= f.d->fields.size())
        {
            onStack.erase(f.path);
            done.insert(f.path);
            stack.pop_back();
        }
    }
    return false;
}

// ─── Default values ──────────────────────────────────────────────────────────

namespace {

Value fieldDefault(const TypeRegistry& reg, const StructField& f,
                   std::unordered_set<std::string>& visiting);

Value structDefault(const TypeRegistry& reg, const std::string& assetPath,
                    std::unordered_set<std::string>& visiting)
{
    Value v;
    v.type = PinType::Struct;
    v.typeName = assetPath;
    StructDef def;
    if (!reg.getStruct(assetPath, def)) return v;                 // unknown → empty struct
    if (!visiting.insert(assetPath).second) return v;             // cycle guard: stop descending
    v.items.reserve(def.fields.size());
    for (const StructField& f : def.fields)
        v.items.push_back(fieldDefault(reg, f, visiting));
    visiting.erase(assetPath);
    return v;
}

Value fieldDefault(const TypeRegistry& reg, const StructField& f,
                   std::unordered_set<std::string>& visiting)
{
    if (f.isArray)
    {
        // The authored slots seed the container; no slots = an empty one.
        Value v; v.type = f.type; v.isArray = true; v.container = f.kind();
        v.typeName = f.typeName;
        v.items = f.defaultValue.items;
        for (Value& it : v.items)
        {
            it.isArray = false;
            it.type = f.type;
            it.typeName = f.typeName;
            if (f.type == PinType::Enum)
            {
                // Slots persist the entry NAME; resolve it like everywhere else.
                EnumDef ed;
                const std::string entry = it.s;
                it.i = 0;
                if (reg.getEnum(f.typeName, ed))
                {
                    if (const EnumEntry* e = ed.findEntry(entry)) it.i = e->value;
                    else if (!ed.entries.empty())                 it.i = ed.entries.front().value;
                }
            }
            else if (f.type == PinType::Struct)
            {
                it = structDefault(reg, f.typeName, visiting);   // elements use their own defaults
            }
        }
        if (v.container == HorizonCode::ContainerKind::Map)
        {
            v.keyType = f.keyType; v.keyTypeName = f.keyTypeName;
            v.keys = f.defaultValue.keys;
            for (Value& k : v.keys)
            {
                k.isArray = false; k.container = HorizonCode::ContainerKind::None;
                k.type = f.keyType; k.typeName = f.keyTypeName;
                if (f.keyType == PinType::Enum)
                {
                    EnumDef ed;
                    const std::string entry = k.s;
                    k.i = 0;
                    if (reg.getEnum(f.keyTypeName, ed))
                    {
                        if (const EnumEntry* e = ed.findEntry(entry)) k.i = e->value;
                        // An entry the definition no longer has DROPS the pair
                        // (below) rather than falling back to the first one —
                        // a fallback would silently merge two keys into one.
                        else k.s.clear();
                    }
                }
            }
            // Keep only the pairs that exist on both sides, and drop enum keys
            // whose entry name no longer resolves.
            std::vector<Value> ks, vs;
            for (size_t i = 0; i < v.keys.size() && i < v.items.size(); ++i)
            {
                if (f.keyType == PinType::Enum && v.keys[i].s.empty()) continue;
                ks.push_back(v.keys[i]); vs.push_back(v.items[i]);
            }
            v.keys = std::move(ks); v.items = std::move(vs);
        }
        return v;
    }
    switch (f.type)
    {
    case PinType::Struct:
        return structDefault(reg, f.typeName, visiting);
    case PinType::Enum:
    {
        Value v; v.type = PinType::Enum; v.typeName = f.typeName;
        // The authored default is the entry NAME (robust across renumbering);
        // resolve it now, falling back to the first entry, then 0.
        EnumDef ed;
        if (reg.getEnum(f.typeName, ed))
        {
            if (const EnumEntry* e = ed.findEntry(f.defaultValue.s)) v.i = e->value;
            else if (!ed.entries.empty())                            v.i = ed.entries.front().value;
        }
        return v;
    }
    default:
    {
        Value v = f.defaultValue;
        v.type = f.type;           // authoritative even if the payload was defaulted
        v.typeName.clear();
        return v;
    }
    }
}

} // namespace

Value TypeRegistry::makeDefaultValue(const std::string& structAssetPath) const
{
    std::unordered_set<std::string> visiting;
    return structDefault(*this, structAssetPath, visiting);
}

Value TypeRegistry::makeFieldDefault(const StructField& f) const
{
    std::unordered_set<std::string> visiting;
    return fieldDefault(*this, f, visiting);
}

// ─── JSON round-trip ─────────────────────────────────────────────────────────
// Payload shapes (CHUNK_ENDF / CHUNK_STDF):
//   enum:   { "entries": [ { "name": "Sword", "value": 0 }, ... ] }
//   struct: { "fields": [ { "name": "hp", "type": 1, "isArray": false,
//                           "typeName": "", "default": <scalar> }, ... ] }
// Scalar default encodings: Float/Int → number, Bool → bool, String → string,
// Vec2 → [x,y], Color → [r,g,b,a], Transform → {"pos":[3],"rot":[3],"scl":[3]},
// Enum → entry name (string). Struct fields and arrays carry no inline default
// (nested defs supply their own; arrays start empty).
// Either item may carry "formerNames": [ "oldName", ... ] after a rename.

namespace {

json defaultToJson(const StructField& f)
{
    const Value& v = f.defaultValue;
    switch (f.type)
    {
    case PinType::Float:  return v.f;
    case PinType::Double: return v.d;
    case PinType::Int:    return v.i;
    case PinType::Bool:   return v.b;
    case PinType::String: return v.s;
    case PinType::Enum:   return v.s;   // entry name
    case PinType::Vec2:   return json::array({ v.v2.x, v.v2.y });
    case PinType::Color:  return json::array({ v.col.x, v.col.y, v.col.z, v.col.w });
    case PinType::Vec3:   return json::array({ v.v3.x, v.v3.y, v.v3.z });
    case PinType::Vec4:   return json::array({ v.v4.x, v.v4.y, v.v4.z, v.v4.w });
    case PinType::Transform:
        return json{ { "pos", { v.tpos.x, v.tpos.y, v.tpos.z } },
                     { "rot", { v.trot.x, v.trot.y, v.trot.z } },
                     { "scl", { v.tscl.x, v.tscl.y, v.tscl.z } } };
    default: return nullptr;
    }
}

// nlohmann's get<float>() and value() throw type_error on a wrong JSON type,
// and a text that merely parses is untrusted (hand-edited asset, MCP payload).
// A vector default whose first n elements are not all numbers is skipped like
// any other mismatched default; the readers below report a wrong-typed field
// so the loaders can refuse the document.
bool isNumberArray(const json& j, size_t n)
{
    if (!j.is_array() || j.size() < n) return false;
    for (size_t i = 0; i < n; ++i)
        if (!j[i].is_number()) return false;
    return true;
}

// A field that is absent leaves `out` as it was; present with the wrong type
// is a refusal.
bool readString(const json& e, const char* key, std::string& out)
{
    const auto it = e.find(key);
    if (it == e.end()) return true;
    if (!it->is_string()) return false;
    out = it->get<std::string>();
    return true;
}

bool readInt(const json& e, const char* key, int& out)
{
    const auto it = e.find(key);
    if (it == e.end()) return true;
    if (!it->is_number()) return false;
    out = it->get<int>();
    return true;
}

bool readBool(const json& e, const char* key, bool& out)
{
    const auto it = e.find(key);
    if (it == e.end()) return true;
    if (!it->is_boolean()) return false;
    out = it->get<bool>();
    return true;
}

void defaultFromJson(const json& j, StructField& f)
{
    Value& v = f.defaultValue;
    switch (f.type)
    {
    case PinType::Float:  if (j.is_number())  v.f = j.get<float>(); break;
    case PinType::Double: if (j.is_number())  v.d = j.get<double>(); break;
    case PinType::Int:    if (j.is_number())  v.i = j.get<int>();   break;
    case PinType::Bool:   if (j.is_boolean()) v.b = j.get<bool>();  break;
    case PinType::String: if (j.is_string())  v.s = j.get<std::string>(); break;
    case PinType::Enum:   if (j.is_string())  v.s = j.get<std::string>(); break;
    case PinType::Vec2:
        if (isNumberArray(j, 2))
            v.v2 = { j[0].get<float>(), j[1].get<float>() };
        break;
    case PinType::Vec3:
        if (isNumberArray(j, 3))
            v.v3 = { j[0].get<float>(), j[1].get<float>(), j[2].get<float>() };
        break;
    case PinType::Vec4:
        if (isNumberArray(j, 4))
            v.v4 = { j[0].get<float>(), j[1].get<float>(), j[2].get<float>(), j[3].get<float>() };
        break;
    case PinType::Color:
        if (isNumberArray(j, 4))
            v.col = { j[0].get<float>(), j[1].get<float>(), j[2].get<float>(), j[3].get<float>() };
        break;
    case PinType::Transform:
        if (j.is_object())
        {
            auto vec3 = [&](const char* key, glm::vec3& out, const glm::vec3& def) {
                out = def;
                auto it = j.find(key);
                if (it != j.end() && isNumberArray(*it, 3))
                    out = { (*it)[0].get<float>(), (*it)[1].get<float>(), (*it)[2].get<float>() };
            };
            vec3("pos", v.tpos, glm::vec3(0.0f));
            vec3("rot", v.trot, glm::vec3(0.0f));
            vec3("scl", v.tscl, glm::vec3(1.0f));
        }
        break;
    default: break;
    }
    v.type = f.type;
}

// The aliases worth persisting: no empties, no duplicates, none that is the
// item's own name or another live name (those can never win a lookup — the
// live name does). Written only when non-empty, so a definition that was
// never renamed keeps the exact bytes it had before aliases existed.
template <class IsLive>
void formerNamesToJson(json& out, const std::string& ownName,
                       const std::vector<std::string>& formerNames, IsLive isLive)
{
    json arr = json::array();
    std::unordered_set<std::string> seen;
    for (const std::string& n : formerNames)
        if (!n.empty() && n != ownName && !isLive(n) && seen.insert(n).second)
            arr.push_back(n);
    if (!arr.empty()) out["formerNames"] = std::move(arr);
}

std::vector<std::string> formerNamesFromJson(const json& e)
{
    std::vector<std::string> out;
    if (auto it = e.find("formerNames"); it != e.end() && it->is_array())
        for (const json& n : *it)
            if (n.is_string() && !n.get<std::string>().empty()) out.push_back(n.get<std::string>());
    return out;
}

} // namespace

std::string TypeRegistry::enumToJson(const EnumDef& def)
{
    json entries = json::array();
    for (const EnumEntry& e : def.entries)
    {
        json je{ { "name", e.name }, { "value", e.value } };
        formerNamesToJson(je, e.name, e.formerNames,
                          [&def](const std::string& n) { return def.isLiveName(n); });
        entries.push_back(std::move(je));
    }
    return json{ { "entries", std::move(entries) } }.dump(2);
}

bool TypeRegistry::enumFromJson(const std::string& text, EnumDef& out)
{
    json j = json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (j.is_discarded() || !j.is_object()) return false;
    // Built aside so a refused document leaves `out` as it was.
    std::vector<EnumEntry> entries;
    if (auto it = j.find("entries"); it != j.end() && it->is_array())
        for (const json& e : *it)
        {
            if (!e.is_object()) continue;
            EnumEntry en;
            if (!readString(e, "name", en.name) || !readInt(e, "value", en.value)) return false;
            en.formerNames = formerNamesFromJson(e);
            if (!en.name.empty()) entries.push_back(std::move(en));
        }
    out.entries = std::move(entries);
    return true;
}

std::string TypeRegistry::structToJson(const StructDef& def)
{
    json fields = json::array();
    for (const StructField& f : def.fields)
    {
        json jf{ { "name", f.name },
                 { "type", static_cast<int>(f.type) },
                 { "isArray", f.isArray },
                 { "typeName", f.typeName } };
        formerNamesToJson(jf, f.name, f.formerNames,
                          [&def](const std::string& n) { return def.isLiveName(n); });
        // "container" is written only for Set/Map, so an array field keeps the
        // exact bytes it had before containers existed.
        if (f.container != HorizonCode::ContainerKind::None &&
            f.container != HorizonCode::ContainerKind::Array)
        {
            jf["container"] = static_cast<int>(f.container);
            if (f.container == HorizonCode::ContainerKind::Map)
            {
                jf["keyType"] = static_cast<int>(f.keyType);
                if (!f.keyTypeName.empty()) jf["keyTypeName"] = f.keyTypeName;
                // Parallel array, never a JSON object — nlohmann's object is a
                // sorted std::map and would silently reorder the keys, and the
                // map's iteration order IS its insertion order.
                // Struct VALUES carry no slot payload (same rule as an array of
                // structs, below), so a map of them seeds empty — persisting
                // keys without values would only produce pairs the loader drops.
                if (f.type != PinType::Struct && !f.defaultValue.keys.empty())
                {
                    json ks = json::array();
                    StructField kf; kf.type = f.keyType; kf.typeName = f.keyTypeName;
                    for (const Value& k : f.defaultValue.keys)
                    {
                        kf.defaultValue = k;
                        kf.defaultValue.type = f.keyType;
                        json d = defaultToJson(kf);
                        if (!d.is_null()) ks.push_back(std::move(d));
                    }
                    if (!ks.empty()) jf["keys"] = std::move(ks);
                }
            }
        }
        if (f.isArray)
        {
            // Authored starting elements. Each slot uses the SCALAR encoding of
            // the element type (enum = entry name); struct elements carry no
            // slot payload — they seed from their own definition.
            if (f.type != PinType::Struct && !f.defaultValue.items.empty())
            {
                json arr = json::array();
                // A SCALAR view of the field — both flags cleared, or kind()
                // would still say Set/Map while encoding one element.
                StructField elem = f;
                elem.isArray = false; elem.container = HorizonCode::ContainerKind::None;
                for (const Value& it : f.defaultValue.items)
                {
                    elem.defaultValue = it;
                    elem.defaultValue.type = f.type;
                    json d = defaultToJson(elem);
                    if (!d.is_null()) arr.push_back(std::move(d));
                }
                if (!arr.empty()) jf["default"] = std::move(arr);
            }
        }
        else if (f.type != PinType::Struct)
        {
            json d = defaultToJson(f);
            if (!d.is_null()) jf["default"] = std::move(d);
        }
        fields.push_back(std::move(jf));
    }
    return json{ { "fields", std::move(fields) } }.dump(2);
}

bool TypeRegistry::structFromJson(const std::string& text, StructDef& out)
{
    json j = json::parse(text, nullptr, /*allow_exceptions=*/false);
    if (j.is_discarded() || !j.is_object()) return false;
    // Built aside so a refused document leaves `out` as it was.
    std::vector<StructField> fields;
    if (auto it = j.find("fields"); it != j.end() && it->is_array())
        for (const json& e : *it)
        {
            if (!e.is_object()) continue;
            StructField f;
            int type = static_cast<int>(PinType::Float);
            int container = static_cast<int>(HorizonCode::ContainerKind::None);
            int keyType = static_cast<int>(PinType::String);
            if (!readString(e, "name", f.name) || !readInt(e, "type", type) ||
                !readBool(e, "isArray", f.isArray) || !readString(e, "typeName", f.typeName) ||
                !readInt(e, "container", container) || !readInt(e, "keyType", keyType) ||
                !readString(e, "keyTypeName", f.keyTypeName))
                return false;
            f.type = static_cast<PinType>(type);
            f.formerNames = formerNamesFromJson(e);
            f.container = static_cast<HorizonCode::ContainerKind>(container);
            // A kind present means container, full stop — the two-field state
            // "Map but not a container" must not survive a load.
            if (f.container != HorizonCode::ContainerKind::None) f.isArray = true;
            f.keyType = static_cast<PinType>(keyType);
            if (auto d = e.find("default"); d != e.end())
            {
                if (f.isArray)
                {
                    f.defaultValue = {};
                    f.defaultValue.isArray = true;
                    f.defaultValue.container = f.kind();
                    f.defaultValue.type = f.type;
                    f.defaultValue.typeName = f.typeName;
                    f.defaultValue.keyType = f.keyType;
                    f.defaultValue.keyTypeName = f.keyTypeName;
                    // One authored slot, decoded through a SCALAR view of the
                    // field (both flags cleared, or elem.kind() would still say
                    // Set/Map and the slot would decode as a container).
                    auto slotOf = [&f](const json& slot, PinType t, const std::string& tn)
                    {
                        StructField elem = f;
                        elem.isArray = false; elem.container = HorizonCode::ContainerKind::None;
                        elem.type = t; elem.typeName = tn;
                        elem.defaultValue = {};
                        defaultFromJson(slot, elem);
                        elem.defaultValue.isArray = false;
                        elem.defaultValue.container = HorizonCode::ContainerKind::None;
                        return std::move(elem.defaultValue);
                    };
                    if (d->is_array())
                        for (const json& slot : *d)
                            f.defaultValue.items.push_back(slotOf(slot, f.type, f.typeName));
                    if (f.kind() == HorizonCode::ContainerKind::Map)
                        if (auto k = e.find("keys"); k != e.end() && k->is_array())
                            for (const json& slot : *k)
                                f.defaultValue.keys.push_back(
                                    slotOf(slot, f.keyType, f.keyTypeName));
                }
                else
                {
                    defaultFromJson(*d, f);
                }
            }
            else
            {
                f.defaultValue.type = f.type;
                f.defaultValue.isArray = f.isArray;
                f.defaultValue.container = f.container;
                f.defaultValue.keyType = f.keyType;
                f.defaultValue.keyTypeName = f.keyTypeName;
            }
            if (!f.name.empty()) fields.push_back(std::move(f));
        }
    out.fields = std::move(fields);
    return true;
}

// ─── Content refresh ─────────────────────────────────────────────────────────

size_t TypeRegistry::refreshFromContent(::ContentManager& cm)
{
    // loadAsset on a StructType/EnumType asset registers the definition as a
    // side effect (see ContentManager), so discovery + load IS the refresh.
    size_t n = 0;
    for (const HE::UUID id : cm.discoverAssets(HE::AssetType::EnumType))
        if (cm.getEnumType(id)) ++n;
    for (const HE::UUID id : cm.discoverAssets(HE::AssetType::StructType))
        if (cm.getStructType(id)) ++n;
    return n;
}

} // namespace HE
