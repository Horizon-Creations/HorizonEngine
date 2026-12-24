#include "HorizonScene/ScriptContext.h"
#include "HorizonScene/EntityActive.h"   // the "Active" switch: no script for what is off
#include <Types/TypeRegistry.h>
#include <algorithm>   // sort — the deterministic key order of an unordered Lua map
#include <functional>
#include <cstdint>
#include <cstring>    // strlen — the engine-enum key prefix
#include <cctype>     // tolower — a handle view's method name
#include <cstdio>     // snprintf — a Double default as a round-tripping Lua literal
#include <iterator>   // std::next — the cooldown sweep in destroyInstance
#include <filesystem>
// For thisLibraryDir(): finding the directory this very library was loaded from.
#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#include "HorizonScene/HorizonWorld.h"
#include "HorizonScene/PhysicsWorld.h"
#include "HorizonScene/ScriptApi.h"
#include "HorizonScene/EngineApi.h"   // HE::impl registry (registry-driven groups)
#include "HorizonScene/Components/ScriptComponent.h"
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <Diagnostics/Log.h>
#include <nlohmann/json.hpp>   // Storage.Database's rows as Lua tables

#include <string>
#include <vector>

extern "C" {
#include <lua.h>
#include <lualib.h>
#include <lauxlib.h>
}

// ─── Registry keys ────────────────────────────────────────────────────────────
static const char* kWorldKey   = "__horizonWorld";
static const char* kPhysicsKey = "__horizonPhysics";
static const char* kContentKey = "__horizonContent";
// Points AT the owning context's m_quitHandler rather than holding a copy, so a
// later setQuitHandler is visible without re-registering anything.
static const char* kQuitKey    = "__horizonQuit";

static HorizonWorld* getWorld(lua_State* L)
{
    lua_getfield(L, LUA_REGISTRYINDEX, kWorldKey);
    auto* w = static_cast<HorizonWorld*>(lua_touserdata(L, -1));
    lua_pop(L, 1);
    return w;
}

static PhysicsWorld* getPhysics(lua_State* L)
{
    lua_getfield(L, LUA_REGISTRYINDEX, kPhysicsKey);
    auto* pw = static_cast<PhysicsWorld*>(lua_touserdata(L, -1));
    lua_pop(L, 1);
    return pw;
}

static ContentManager* getContent(lua_State* L)
{
    lua_getfield(L, LUA_REGISTRYINDEX, kContentKey);
    auto* cm = static_cast<ContentManager*>(lua_touserdata(L, -1));
    lua_pop(L, 1);
    return cm;
}

static const std::function<void()>* getQuit(lua_State* L)
{
    lua_getfield(L, LUA_REGISTRYINDEX, kQuitKey);
    auto* q = static_cast<const std::function<void()>*>(lua_touserdata(L, -1));
    lua_pop(L, 1);
    return q;
}

// THE one place in this backend that builds a Ctx. Every Lua call goes through
// it, because the alternative is what this file used to do: each call site
// assembled its own, and each one filled in the three handles the Lua registry
// happens to hold. Everything else — audio, the entity host, the HorizonCode
// runtime — silently stayed null, so those HE::impl rows returned their neutral
// default and every audio row was a no-op in every Lua script ever written. One
// builder means the next row added to HE::impl works from Lua on the day it
// lands, instead of the day someone notices.
static HE::impl::Ctx apiCtx(lua_State* L)
{
    const ScriptContext::HostServices& hs = ScriptContext::hostServices();
    // Assigned member by member rather than built as an aggregate: Ctx grows,
    // and a positional list silently mis-assigns when a field is inserted.
    HE::impl::Ctx c{};
    c.world    = getWorld(L);
    c.physics  = getPhysics(L);
    c.content  = getContent(L);
    c.audio    = hs.audio;
    c.entities = hs.entities;
    c.runtime  = hs.runtime;
    // `self` stays 0, and that is the answer, not an omission: a Lua script is
    // not a HorizonCode instance, so there is no object id to name. The rows
    // that ask (entity.self, entity.selfObject) correctly report "no object".
    c.self          = 0;
    c.createObject  = hs.createObject;
    c.destroyObject = hs.destroyObject;
    c.antiCheat     = hs.antiCheat;
    c.net           = hs.net;
    // The window, tray, menu, notification and autostart callbacks, bound by
    // the host's own binder so a script reaches what a graph reaches. Before
    // `self` and quit below: those two are this builder's answer, not the host's.
    if (hs.bindCtx) hs.bindCtx(c);
    c.self = 0;
    // What "quit" means, as the host bound it — Engine.Platform.App.quit is a logged
    // no-op without it, so a Lua-only project could not close its own game. Read
    // from the registry rather than from HostServices: the quit hook predates
    // that holder and points AT the owning context's member, so a later
    // setQuitHandler is visible without re-registering anything.
    if (const std::function<void()>* quit = getQuit(L); quit && *quit) c.requestQuit = *quit;
    return c;
}

// ─── Registry-driven engine API (HE::impl) ─────────────────────────────────────
// One generic dispatcher marshals HorizonCode Values by pin type, so a whole
// group of engine functions is exposed by iterating the registry — no per-function
// C shim. The Value ABI carries a vec2 as 2 numbers and a Color as 4, so
// scalars/vectors read and return the familiar way. Every public row arrives as
// Engine.<Module>.<Submodule>.<fn> (registerEngineApi below).

// ── Struct values on the Lua boundary ────────────────────────────────────────
// A struct crosses as a plain table: named fields plus `__type` = the
// definition asset's path (what Engine.Scripting.HorizonCode.structs.<Name>() emit).
// Field encodings inside the table: Vec2 = {x, y}, Color = {r, g, b, a},
// Transform = { pos={x,y,z}, rot={x,y,z}, scl={x,y,z} }, arrays = sequences,
// nested structs = nested tables. Missing fields keep the definition default;
// unknown keys are ignored. Depth-capped so a self-referencing table degrades
// instead of recursing forever.
static HorizonCode::Value luaToStructValue(lua_State* L, int idx, int depth, const char* typeHint = nullptr);
static void luaPushStructTable(lua_State* L, const HorizonCode::Value& v, int depth);

static void luaPushVec3Table(lua_State* L, const glm::vec3& v)
{
    lua_createtable(L, 3, 0);
    lua_pushnumber(L, v.x); lua_rawseti(L, -2, 1);
    lua_pushnumber(L, v.y); lua_rawseti(L, -2, 2);
    lua_pushnumber(L, v.z); lua_rawseti(L, -2, 3);
}
static glm::vec3 luaToVec3(lua_State* L, int idx, const glm::vec3& def)
{
    glm::vec3 r = def;
    if (!lua_istable(L, idx)) return r;
    for (int i = 0; i < 3; ++i)
    { lua_rawgeti(L, idx, i + 1); if (lua_isnumber(L, -1)) r[i] = (float)lua_tonumber(L, -1); lua_pop(L, 1); }
    return r;
}

// An Engine.Vec3 / Engine.Vec2 object (the bootstrap's), as the public API's
// results and every event's vector argument arrive (backlog B: uniformly).
static void luaPushEngineVector(lua_State* L, const HorizonCode::Value& v, HorizonCode::PinType t)
{
    const bool two = t == HorizonCode::PinType::Vec2;
    lua_getglobal(L, "Engine");
    lua_getfield(L, -1, two ? "Vec2" : "Vec3");
    lua_getfield(L, -1, "new");
    if (two) { lua_pushnumber(L, v.v2.x); lua_pushnumber(L, v.v2.y); }
    else     { lua_pushnumber(L, v.v3.x); lua_pushnumber(L, v.v3.y); lua_pushnumber(L, v.v3.z); }
    lua_call(L, two ? 2 : 3, 1);
    lua_replace(L, -3);
    lua_pop(L, 1);
}

// Push ONE field value as ONE Lua value (unlike the top-level ABI, which
// spreads Vec2/Color — inside a table each field is a single slot).
static void luaPushFieldValue(lua_State* L, const HorizonCode::Value& v, int depth)
{
    using P = HorizonCode::PinType;
    // A MAP crosses as a plain key→value table PLUS a `__keys` array holding the
    // iteration order. Lua tables have no order of their own, and the whole
    // point of a HorizonCode map is that it has one — without the sidecar a
    // script could read the pairs but never the sequence, and a value handed
    // back would come home shuffled.
    if (v.kind() == HorizonCode::ContainerKind::Map)
    {
        const size_t n = std::min(v.keys.size(), v.items.size());
        lua_createtable(L, 0, (int)n + 1);
        for (size_t i = 0; i < n; ++i)
        {
            HorizonCode::Value key = v.keys[i]; key.isArray = false;
            key.container = HorizonCode::ContainerKind::None;
            HorizonCode::Value val = v.items[i]; val.isArray = false;
            val.container = HorizonCode::ContainerKind::None;
            luaPushFieldValue(L, key, depth + 1);
            luaPushFieldValue(L, val, depth + 1);
            lua_rawset(L, -3);
        }
        lua_createtable(L, (int)n, 0);
        for (size_t i = 0; i < n; ++i)
        {
            HorizonCode::Value key = v.keys[i]; key.isArray = false;
            key.container = HorizonCode::ContainerKind::None;
            luaPushFieldValue(L, key, depth + 1);
            lua_rawseti(L, -2, (int)i + 1);
        }
        lua_setfield(L, -2, "__keys");
        return;
    }
    // Array AND Set: an ordered list. A set's items ARE its iteration order, so
    // the two look the same from Lua — the declared type decides which it is,
    // and a list coming back into a set is de-duplicated there.
    if (v.isArray)
    {
        lua_createtable(L, (int)v.items.size(), 0);
        for (size_t i = 0; i < v.items.size(); ++i)
        {
            HorizonCode::Value item = v.items[i];
            item.isArray = false;
            item.container = HorizonCode::ContainerKind::None;
            luaPushFieldValue(L, item, depth + 1);
            lua_rawseti(L, -2, (int)i + 1);
        }
        return;
    }
    // A handle the engine hands a script (typeName "handle:<Name>", e.g. an
    // event's Player or WidgetElement) arrives as its object, Engine.<Name>.new(id),
    // the same one the public API's functions answer.
    if ((v.type == P::Int || v.type == P::Ref) && v.typeName.rfind("handle:", 0) == 0)
    {
        const lua_Integer id = v.type == P::Ref ? static_cast<lua_Integer>(v.ref) : v.i;
        const int top = lua_gettop(L);
        lua_getglobal(L, "Engine");
        if (lua_istable(L, -1) && lua_getfield(L, -1, v.typeName.c_str() + 7) == LUA_TTABLE &&
            lua_getfield(L, -1, "new") == LUA_TFUNCTION)
        {
            lua_pushinteger(L, id);
            lua_call(L, 1, 1);                         // [Engine, H, object]
            lua_replace(L, top + 1);
            lua_settop(L, top + 1);
            return;
        }
        lua_settop(L, top);                            // no such handle: the number, below
    }
    switch (v.type)
    {
    case P::Bool:   lua_pushboolean(L, v.b); break;
    case P::Double: lua_pushnumber(L, v.d); break;
    case P::Int:    lua_pushinteger(L, v.i); break;
    case P::Enum:   lua_pushinteger(L, v.i); break;
    case P::Ref:    lua_pushinteger(L, static_cast<lua_Integer>(v.ref)); break;   // an object reference
    case P::String: lua_pushlstring(L, v.s.data(), v.s.size()); break;   // may hold zero bytes (string.pack)
    case P::Vec2:
        lua_createtable(L, 2, 0);
        lua_pushnumber(L, v.v2.x); lua_rawseti(L, -2, 1);
        lua_pushnumber(L, v.v2.y); lua_rawseti(L, -2, 2);
        break;
    case P::Color:
        lua_createtable(L, 4, 0);
        lua_pushnumber(L, v.col.x); lua_rawseti(L, -2, 1);
        lua_pushnumber(L, v.col.y); lua_rawseti(L, -2, 2);
        lua_pushnumber(L, v.col.z); lua_rawseti(L, -2, 3);
        lua_pushnumber(L, v.col.w); lua_rawseti(L, -2, 4);
        break;
    case P::Vec3:   luaPushVec3Table(L, v.v3); break;     // an element of a list: {x, y, z}
    case P::Vec4:
        lua_createtable(L, 4, 0);
        lua_pushnumber(L, v.v4.x); lua_rawseti(L, -2, 1);
        lua_pushnumber(L, v.v4.y); lua_rawseti(L, -2, 2);
        lua_pushnumber(L, v.v4.z); lua_rawseti(L, -2, 3);
        lua_pushnumber(L, v.v4.w); lua_rawseti(L, -2, 4);
        break;
    case P::Transform:
        lua_createtable(L, 0, 3);
        luaPushVec3Table(L, v.tpos); lua_setfield(L, -2, "pos");
        luaPushVec3Table(L, v.trot); lua_setfield(L, -2, "rot");
        luaPushVec3Table(L, v.tscl); lua_setfield(L, -2, "scl");
        break;
    case P::Struct:
        luaPushStructTable(L, v, depth + 1);
        break;
    case P::Float:
    default:        lua_pushnumber(L, v.f); break;
    }
}

static void luaPushStructTable(lua_State* L, const HorizonCode::Value& v, int depth)
{
    HE::StructDef def;
    if (depth > 16 || !HE::TypeRegistry::instance().getStruct(v.typeName, def))
    { lua_pushnil(L); return; }
    lua_createtable(L, 0, (int)def.fields.size() + 1);
    lua_pushstring(L, v.typeName.c_str());
    lua_setfield(L, -2, "__type");
    for (size_t i = 0; i < def.fields.size(); ++i)
    {
        if (i < v.items.size()) luaPushFieldValue(L, v.items[i], depth);
        else                    luaPushFieldValue(L, HorizonCode::Value{}, depth);
        lua_setfield(L, -2, def.fields[i].name.c_str());
    }
}

// Read ONE field value from ONE Lua slot at absolute index `idx`.
static HorizonCode::Value luaToFieldValue(lua_State* L, int idx, const HE::StructField& f, int depth)
{
    using P = HorizonCode::PinType; using V = HorizonCode::Value;
    using CK = HorizonCode::ContainerKind;
    // A SCALAR view of the field, for decoding one element or one key.
    auto scalarField = [&f](P t, const std::string& tn)
    {
        HE::StructField e = f;
        e.isArray = false; e.container = CK::None;
        e.type = t; e.typeName = tn;
        return e;
    };
    if (f.kind() == CK::Map)
    {
        V map; map.isArray = true; map.container = CK::Map;
        map.type = f.type; map.typeName = f.typeName;
        map.keyType = f.keyType; map.keyTypeName = f.keyTypeName;
        if (lua_istable(L, idx) && depth <= 16)
        {
            const HE::StructField kf = scalarField(f.keyType, f.keyTypeName);
            const HE::StructField vf = scalarField(f.type, f.typeName);
            auto take = [&](const V& key)
            {
                for (const V& have : map.keys)
                    if (HorizonCode::scalarValueEquals(have, key, f.keyType)) return;
                luaPushFieldValue(L, key, depth + 1);   // look the value up by this key
                lua_rawget(L, idx);
                map.keys.push_back(key);
                map.items.push_back(luaToFieldValue(L, lua_gettop(L), vf, depth + 1));
                lua_pop(L, 1);
            };
            lua_getfield(L, idx, "__keys");
            if (lua_istable(L, -1))
            {
                // The order the engine handed out, or one the script built on
                // purpose: authoritative.
                const int order = lua_gettop(L);
                const int n = (int)lua_rawlen(L, order);
                for (int i = 1; i <= n; ++i)
                {
                    lua_rawgeti(L, order, i);
                    take(luaToFieldValue(L, lua_gettop(L), kf, depth + 1));
                    lua_pop(L, 1);
                }
                lua_pop(L, 1);
            }
            else
            {
                lua_pop(L, 1);
                // A table a script built by hand, with no order attached. `pairs`
                // order is a hash-table artefact and would differ between runs,
                // so the keys are SORTED instead: arbitrary, but the same every
                // time, which is the property the map actually needs.
                std::vector<V> keys;
                lua_pushnil(L);
                while (lua_next(L, idx) != 0)
                {
                    lua_pop(L, 1);                       // drop the value, keep the key
                    // Read a COPY of the key: lua_tostring converts a numeric
                    // key IN PLACE, and mutating the table's key mid-traversal
                    // is what breaks lua_next.
                    lua_pushvalue(L, -1);
                    const bool sidecar = lua_type(L, -1) == LUA_TSTRING &&
                                         std::string(lua_tostring(L, -1)) == "__keys";
                    if (!sidecar)
                        keys.push_back(luaToFieldValue(L, lua_gettop(L), kf, depth + 1));
                    lua_pop(L, 1);
                }
                std::sort(keys.begin(), keys.end(), [&](const V& a, const V& b)
                {
                    return f.keyType == P::String ? a.s < b.s
                         : f.keyType == P::Ref    ? a.ref < b.ref
                                                  : a.i < b.i;   // Int and Enum
                });
                for (const V& k : keys) take(k);
            }
        }
        return map;
    }
    if (f.isArray)
    {
        V arr; arr.isArray = true; arr.container = f.kind();
        arr.type = f.type; arr.typeName = f.typeName;
        if (lua_istable(L, idx) && depth <= 16)
        {
            const HE::StructField elem = scalarField(f.type, f.typeName);
            const int n = (int)lua_rawlen(L, idx);
            for (int i = 1; i <= n; ++i)
            {
                lua_rawgeti(L, idx, i);
                V item = luaToFieldValue(L, lua_gettop(L), elem, depth + 1);
                lua_pop(L, 1);
                if (arr.container == CK::Set)
                {
                    // A list from a script may repeat; a set keeps the FIRST
                    // occurrence, exactly like Set Add.
                    bool dup = false;
                    for (const V& have : arr.items)
                        if (HorizonCode::scalarValueEquals(have, item, f.type)) { dup = true; break; }
                    if (dup) continue;
                }
                arr.items.push_back(std::move(item));
            }
        }
        return arr;
    }
    switch (f.type)
    {
    case P::Bool:   return V::ofBool(lua_toboolean(L, idx) != 0);
    case P::Double: return V::ofDouble(lua_tonumber(L, idx));
    case P::Int:    return V::ofInt((int)lua_tointeger(L, idx));
    case P::Enum:
    {
        V v; v.type = P::Enum; v.typeName = f.typeName; v.i = (int)lua_tointeger(L, idx);
        return v;
    }
    case P::String: return V::ofString(lua_isstring(L, idx) ? lua_tostring(L, idx) : "");
    case P::Vec2:
    {
        glm::vec2 r{ 0.0f };
        if (lua_istable(L, idx))
            for (int i = 0; i < 2; ++i)
            { lua_rawgeti(L, idx, i + 1); if (lua_isnumber(L, -1)) r[i] = (float)lua_tonumber(L, -1); lua_pop(L, 1); }
        return V::ofVec2(r);
    }
    case P::Color:
    {
        glm::vec4 r{ 0.0f, 0.0f, 0.0f, 1.0f };
        if (lua_istable(L, idx))
            for (int i = 0; i < 4; ++i)
            { lua_rawgeti(L, idx, i + 1); if (lua_isnumber(L, -1)) r[i] = (float)lua_tonumber(L, -1); lua_pop(L, 1); }
        return V::ofColor(r);
    }
    case P::Transform:
    {
        glm::vec3 p{ 0.0f }, rot{ 0.0f }, scl{ 1.0f };
        if (lua_istable(L, idx))
        {
            lua_getfield(L, idx, "pos"); p   = luaToVec3(L, lua_gettop(L), p);   lua_pop(L, 1);
            lua_getfield(L, idx, "rot"); rot = luaToVec3(L, lua_gettop(L), rot); lua_pop(L, 1);
            lua_getfield(L, idx, "scl"); scl = luaToVec3(L, lua_gettop(L), scl); lua_pop(L, 1);
        }
        return V::ofTransform(p, rot, scl);
    }
    case P::Struct:
        return luaToStructValue(L, idx, depth + 1);
    case P::Float:
    default:        return V::ofFloat((float)lua_tonumber(L, idx));
    }
}

static HorizonCode::Value luaToStructValue(lua_State* L, int idx, int depth, const char* typeHint)
{
    using P = HorizonCode::PinType;
    HorizonCode::Value v; v.type = P::Struct;
    if (depth > 16 || !lua_istable(L, idx)) return v;
    idx = lua_absindex(L, idx);
    lua_getfield(L, idx, "__type");
    if (lua_isstring(L, -1)) v.typeName = lua_tostring(L, -1);
    // A typed pin (Settings.Display.setResolution) names its struct: a plain table will do.
    else if (typeHint) v.typeName = typeHint;
    lua_pop(L, 1);
    HE::StructDef def;
    if (!HE::TypeRegistry::instance().getStruct(v.typeName, def)) return v;
    // Seed the definition defaults, then overwrite fields present in the table.
    v = HE::TypeRegistry::instance().makeDefaultValue(v.typeName);
    for (size_t i = 0; i < def.fields.size(); ++i)
    {
        lua_getfield(L, idx, def.fields[i].name.c_str());
        if (!lua_isnil(L, -1) && i < v.items.size())
            v.items[i] = luaToFieldValue(L, lua_gettop(L), def.fields[i], depth);
        lua_pop(L, 1);
    }
    return v;
}

static HorizonCode::Value luaReadValue(lua_State* L, int& idx, HorizonCode::PinType t)
{
    using P = HorizonCode::PinType; using V = HorizonCode::Value;
    switch (t)
    {
    case P::Bool:   return V::ofBool(lua_toboolean(L, idx++) != 0);
    // A Lua number is a double already — the whole point of this pin type is
    // that nothing narrows it on the way in.
    case P::Double: return V::ofDouble(luaL_checknumber(L, idx++));
    case P::Int:    return V::ofInt(static_cast<int>(luaL_checkinteger(L, idx++)));
    case P::Enum:   return V::ofInt(static_cast<int>(luaL_checkinteger(L, idx++)));
    case P::String: { size_t len = 0; const char* s = luaL_checklstring(L, idx++, &len);
                      return V::ofString(std::string(s, len)); }   // whole, zero bytes included
    case P::Vec2:   { float x = (float)luaL_checknumber(L, idx++), y = (float)luaL_checknumber(L, idx++);
                      return V::ofVec2({ x, y }); }
    case P::Color:  { float r = (float)luaL_checknumber(L, idx++), g = (float)luaL_checknumber(L, idx++),
                            b = (float)luaL_checknumber(L, idx++), a = (float)luaL_checknumber(L, idx++);
                      return V::ofColor({ r, g, b, a }); }
    // A Vec3 takes THREE numbers, not four. That is the point of the type
    // existing: World.Transform.setPosition(e, x, y, z) used to demand a
    // fourth number nobody had, because the parameter was a Color.
    case P::Vec3:   { float x = (float)luaL_checknumber(L, idx++), y = (float)luaL_checknumber(L, idx++),
                            z = (float)luaL_checknumber(L, idx++);
                      return V::ofVec3({ x, y, z }); }
    case P::Vec4:   { float x = (float)luaL_checknumber(L, idx++), y = (float)luaL_checknumber(L, idx++),
                            z = (float)luaL_checknumber(L, idx++), w = (float)luaL_checknumber(L, idx++);
                      return V::ofVec4({ x, y, z, w }); }
    case P::Ref:    return V::ofRef(static_cast<uint32_t>(luaL_checkinteger(L, idx++)));
    case P::Struct: return luaToStructValue(L, idx++, 0);
    case P::Float:
    default:        return V::ofFloat((float)luaL_checknumber(L, idx++));
    }
}

static int luaPushValue(lua_State* L, const HorizonCode::Value& v, HorizonCode::PinType t)
{
    using P = HorizonCode::PinType;
    switch (t)
    {
    case P::Bool:   lua_pushboolean(L, v.b); return 1;
    case P::Double: lua_pushnumber(L, v.d); return 1;
    case P::Int:    lua_pushinteger(L, v.i); return 1;
    case P::String: lua_pushlstring(L, v.s.data(), v.s.size()); return 1;
    case P::Vec2:   lua_pushnumber(L, v.v2.x); lua_pushnumber(L, v.v2.y); return 2;
    case P::Color:  lua_pushnumber(L, v.col.x); lua_pushnumber(L, v.col.y);
                    lua_pushnumber(L, v.col.z); lua_pushnumber(L, v.col.w); return 4;
    case P::Vec3:   lua_pushnumber(L, v.v3.x); lua_pushnumber(L, v.v3.y);
                    lua_pushnumber(L, v.v3.z); return 3;
    case P::Vec4:   lua_pushnumber(L, v.v4.x); lua_pushnumber(L, v.v4.y);
                    lua_pushnumber(L, v.v4.z); lua_pushnumber(L, v.v4.w); return 4;
    case P::Ref:    lua_pushinteger(L, static_cast<lua_Integer>(v.ref)); return 1;
    case P::Enum:   lua_pushinteger(L, v.i); return 1;
    case P::Struct: luaPushStructTable(L, v, 0); return 1;
    case P::Float:
    default:        lua_pushnumber(L, v.f); return 1;
    }
}

// Upvalue 1 = the ApiFn* (a stable pointer into the process-lifetime registry).
static int lua_engine_dispatch(lua_State* L)
{
    const auto* fn = static_cast<const HE::impl::ApiFn*>(lua_touserdata(L, lua_upvalueindex(1)));
    if (!fn) return 0;
    HE::impl::Ctx c = apiCtx(L);
    std::vector<HorizonCode::Value> args; args.reserve(fn->params.size());
    int idx = 1;
    const bool engineRow = HE::impl::isEngineApiId(fn->id);
    for (const auto& p : fn->params)
    {
        // The public API's trailing parameters may be left off; the row answers
        // with its default (Physics.Query's layerMask = every channel, not 0).
        if (engineRow && lua_isnone(L, idx)) break;
        // A list of ids (Physics.Query's excluded): a table of handles or numbers.
        if (engineRow && p.isArray && p.type == HorizonCode::PinType::Int)
        {
            HorizonCode::Value list = HorizonCode::Value::ofArray(HorizonCode::PinType::Int);
            if (lua_istable(L, idx))
                for (lua_Integer k = 1, n = static_cast<lua_Integer>(lua_rawlen(L, idx)); k <= n; ++k)
                {
                    lua_rawgeti(L, idx, k);
                    if (lua_istable(L, -1)) { lua_getfield(L, -1, "id"); lua_replace(L, -2); }
                    list.items.push_back(HorizonCode::Value::ofInt(static_cast<int>(lua_tointeger(L, -1))));
                    lua_pop(L, 1);
                }
            ++idx;
            args.push_back(std::move(list));
            continue;
        }
        // A list of strings (Platform.Process.run's args): a table of strings.
        if (engineRow && p.isArray && p.type == HorizonCode::PinType::String)
        {
            HorizonCode::Value list = HorizonCode::Value::ofArray(HorizonCode::PinType::String);
            if (lua_istable(L, idx))
                for (lua_Integer k = 1, n = static_cast<lua_Integer>(lua_rawlen(L, idx)); k <= n; ++k)
                {
                    lua_rawgeti(L, idx, k);
                    const char* s = lua_tostring(L, -1);
                    list.items.push_back(HorizonCode::Value::ofString(s ? s : ""));
                    lua_pop(L, 1);
                }
            ++idx;
            args.push_back(std::move(list));
            continue;
        }
        // A handle (Engine.Entity…) arrives as its object; its id is the pin's value.
        // An untyped Int pin of the public API takes one too (Entity.spawn's parent).
        if (((p.handle && *p.handle) || (engineRow && p.type == HorizonCode::PinType::Int)) &&
            lua_istable(L, idx))
        {
            // An Engine.Entity for an Object pin stays the entity (an Int): the
            // row takes it as that entity's object (C++'s Entity → Object).
            bool entityForObject = false;
            if (p.type == HorizonCode::PinType::Ref && p.handle && std::strcmp(p.handle, "Object") == 0 &&
                lua_getmetatable(L, idx))
            {
                lua_getglobal(L, "Engine");
                if (lua_istable(L, -1)) lua_getfield(L, -1, "Entity"); else lua_pushnil(L);
                entityForObject = lua_rawequal(L, -1, -3) != 0;
                lua_pop(L, 3);
            }
            lua_getfield(L, idx++, "id");
            // An object handle (Engine.Player…) rides a Ref pin.
            args.push_back(p.type == HorizonCode::PinType::Ref && !entityForObject
                ? HorizonCode::Value::ofRef(static_cast<uint32_t>(lua_tointeger(L, -1)))
                : HorizonCode::Value::ofInt(static_cast<int>(lua_tointeger(L, -1))));
            lua_pop(L, 1);
            continue;
        }
        // An Engine.Vec2 (or any {x, y} / {1, 2} table) for a Vec2 pin; two
        // numbers still work (the form every Vec2 pin took before Engine.Vec2).
        if (engineRow && p.type == HorizonCode::PinType::Vec2 && !p.isArray && lua_istable(L, idx))
        {
            float xy[2] = { 0.0f, 0.0f };
            const char* names[2] = { "x", "y" };
            for (int k = 0; k < 2; ++k)
            {
                lua_getfield(L, idx, names[k]);
                if (lua_isnil(L, -1)) { lua_pop(L, 1); lua_rawgeti(L, idx, k + 1); }
                xy[k] = static_cast<float>(lua_tonumber(L, -1));
                lua_pop(L, 1);
            }
            ++idx;
            args.push_back(HorizonCode::Value::ofVec2({ xy[0], xy[1] }));
            continue;
        }
        // The public API takes an Engine.Vec3 (or any {x, y, z} table) for a Vec3 pin.
        if (engineRow && p.type == HorizonCode::PinType::Vec3 && !p.isArray && lua_istable(L, idx))
        {
            float xyz[3] = { 0.0f, 0.0f, 0.0f };
            const char* names[3] = { "x", "y", "z" };
            for (int k = 0; k < 3; ++k)
            {
                lua_getfield(L, idx, names[k]);
                if (lua_isnil(L, -1)) { lua_pop(L, 1); lua_rawgeti(L, idx, k + 1); }
                xyz[k] = static_cast<float>(lua_tonumber(L, -1));
                lua_pop(L, 1);
            }
            ++idx;
            args.push_back(HorizonCode::Value::ofVec3({ xyz[0], xyz[1], xyz[2] }));
            continue;
        }
        if (p.type == HorizonCode::PinType::Struct && !p.isArray && p.typeName && *p.typeName)
        {
            args.push_back(luaToStructValue(L, idx++, 0, p.typeName));
            continue;
        }
        // A Color: a table ({r, g, b, a} or {1, 0.5, 0}), or, as the row's LAST
        // parameter, 1..4 numbers (Material.setParam(e, "Roughness", 0.7), the
        // flat setMaterialParam's form). Missing components are 0, as they were.
        if (engineRow && p.type == HorizonCode::PinType::Color && !p.isArray &&
            (lua_istable(L, idx) || &p == &fn->params.back()))
        {
            float rgba[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
            if (lua_istable(L, idx))
            {
                const char* names[4] = { "r", "g", "b", "a" };
                for (int k = 0; k < 4; ++k)
                {
                    lua_getfield(L, idx, names[k]);
                    if (lua_isnil(L, -1)) { lua_pop(L, 1); lua_rawgeti(L, idx, k + 1); }
                    rgba[k] = static_cast<float>(lua_tonumber(L, -1));
                    lua_pop(L, 1);
                }
                ++idx;
            }
            else
                for (int k = 0; k < 4 && lua_type(L, idx) == LUA_TNUMBER; ++k)
                    rgba[k] = static_cast<float>(lua_tonumber(L, idx++));
            args.push_back(HorizonCode::Value::ofColor({ rgba[0], rgba[1], rgba[2], rgba[3] }));
            continue;
        }
        args.push_back(luaReadValue(L, idx, p.type));
    }
    const std::vector<HorizonCode::Value> res = fn->invoke(c, args);
    int pushed = 0;
    for (size_t i = 0; i < fn->results.size(); ++i)
    {
        if (fn->results[i].isArray)
        {
            // A LIST result (Physics.Query.raycastAll…) is ONE
            // table, whatever the element type. luaPushValue below goes by the declared TYPE
            // alone, so without this a list of ints came back as the number 0 and the row was
            // unusable from Lua. A row that returned nothing for a list result is an empty list.
            HorizonCode::Value list = i < res.size() ? res[i] : HorizonCode::Value{};
            list.isArray = true;
            luaPushFieldValue(L, list, 0);
            ++pushed;
        }
        else if (engineRow && (fn->results[i].type == HorizonCode::PinType::Vec3 ||
                               fn->results[i].type == HorizonCode::PinType::Vec2))
        {
            // One Engine.Vec3 / Engine.Vec2, not loose numbers.
            luaPushEngineVector(L, i < res.size() ? res[i] : HorizonCode::Value{}, fn->results[i].type);
            ++pushed;
        }
        else if (const char* h = fn->results[i].handle; h && *h)
        {
            // A handle result is its object: Engine.<Handle>.new(id).
            lua_getglobal(L, "Engine");
            lua_getfield(L, -1, h);
            lua_getfield(L, -1, "new");
            lua_pushinteger(L, i >= res.size() ? 0
                               : fn->results[i].type == HorizonCode::PinType::Ref ? static_cast<lua_Integer>(res[i].ref)
                                                                                 : res[i].i);
            lua_call(L, 1, 1);
            lua_replace(L, -3);
            lua_pop(L, 1);
            ++pushed;
        }
        else
            pushed += luaPushValue(L, i < res.size() ? res[i] : HorizonCode::Value{}, fn->results[i].type);
    }
    return pushed;
}

// A container travels with ONE element type, its first element's (ValueWire).
// {1.5, 2} is a Float and an Int to luaGuessValue, and the 2 would arrive as 0:
// numbers of both kinds in one container are all made Float.
static void luaUnifyNumbers(std::vector<HorizonCode::Value>& items)
{
    using P = HorizonCode::PinType;
    if (std::none_of(items.begin(), items.end(), [](const auto& v) { return v.type == P::Float; })) return;
    for (HorizonCode::Value& v : items)
        if (v.type == P::Int && !v.isArray) v = HorizonCode::Value::ofFloat((float)v.i);
}

// ── The three rows the generic dispatcher cannot express (plan §7.2) ─────────
// Every other row has a fixed parameter list, and the dispatcher reads exactly
// that many values off the stack. A remote call's arguments are whatever the
// called function takes, which the caller knows and the registry does not — so
// these three are hand-written, read their arguments VARIADICALLY, and are
// installed OVER the generic closures afterwards.
//
// The types come from the Lua values themselves, since there is no declared pin
// to read them from: a boolean is a Bool, an integer an Int, any other number a
// Float, a string a String, a table an array of the same (or a map, when it
// carries the `__keys` sidecar every map takes across this boundary). The host
// checks the list against the function's signature and treats the numeric types
// as one family, precisely because a script's 40 could honestly be either.
static HorizonCode::Value luaGuessValue(lua_State* L, int idx, int depth)
{
    using P = HorizonCode::PinType;
    using V = HorizonCode::Value;
    if (depth > 8) return V{};
    // By the value's own type: lua_isnumber also says yes to the string "1337".
    switch (lua_type(L, idx))
    {
    case LUA_TBOOLEAN: return V::ofBool(lua_toboolean(L, idx) != 0);
    case LUA_TNUMBER:
        return lua_isinteger(L, idx) ? V::ofInt((int)lua_tointeger(L, idx))
                                     : V::ofFloat((float)lua_tonumber(L, idx));
    case LUA_TSTRING:
    {
        size_t len = 0;
        const char* s = lua_tolstring(L, idx, &len);
        return V::ofString(std::string(s, len));   // whole, zero bytes included
    }
    default: break;
    }
    if (!lua_istable(L, idx)) return V{};

    const int t = lua_absindex(L, idx);
    // The public API's objects: an Engine.Vec3 (x, y, z) and a handle (its id).
    if (lua_getmetatable(L, t))
    {
        lua_pop(L, 1);
        lua_getfield(L, t, "x");
        const bool isVec = lua_isnumber(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, t, "z");
        const bool hasZ = lua_isnumber(L, -1);
        lua_pop(L, 1);
        if (isVec && !hasZ)
        {
            lua_getfield(L, t, "x"); const float x = static_cast<float>(lua_tonumber(L, -1)); lua_pop(L, 1);
            lua_getfield(L, t, "y"); const float y = static_cast<float>(lua_tonumber(L, -1)); lua_pop(L, 1);
            return V::ofVec2({ x, y });
        }
        if (isVec)
        {
            float xyz[3] = { 0.0f, 0.0f, 0.0f };
            const char* names[3] = { "x", "y", "z" };
            for (int k = 0; k < 3; ++k)
            {
                lua_getfield(L, t, names[k]);
                xyz[k] = static_cast<float>(lua_tonumber(L, -1));
                lua_pop(L, 1);
            }
            return V::ofVec3({ xyz[0], xyz[1], xyz[2] });
        }
        lua_getfield(L, t, "id");
        if (lua_isinteger(L, -1))
        {
            const int id = static_cast<int>(lua_tointeger(L, -1));
            lua_pop(L, 1);
            return V::ofInt(id);
        }
        lua_pop(L, 1);
    }
    // A map, in the shape luaPushFieldValue writes and luaToStructValue reads:
    // the pairs plus `__keys` carrying the authored ORDER, which a plain table
    // would lose (Memory `horizoncode-containers`).
    lua_getfield(L, t, "__keys");
    if (lua_istable(L, -1))
    {
        const int keys = lua_absindex(L, -1);
        HorizonCode::Value map;
        map.isArray   = true;
        map.container = HorizonCode::ContainerKind::Map;
        const lua_Integer n = (lua_Integer)lua_rawlen(L, keys);
        for (lua_Integer i = 1; i <= n; ++i)
        {
            lua_rawgeti(L, keys, i);
            HorizonCode::Value k = luaGuessValue(L, lua_gettop(L), depth + 1);
            lua_gettable(L, t);                      // consumes the key, pushes the value
            map.items.push_back(luaGuessValue(L, lua_gettop(L), depth + 1));
            lua_pop(L, 1);
            map.keyType = k.type;
            map.keys.push_back(std::move(k));
        }
        luaUnifyNumbers(map.items);
        if (!map.items.empty()) map.type = map.items.front().type;
        lua_pop(L, 1);                               // __keys
        return map;
    }
    lua_pop(L, 1);                                   // the nil (or non-table) __keys

    HorizonCode::Value arr;
    arr.isArray   = true;
    arr.container = HorizonCode::ContainerKind::Array;
    const lua_Integer n = (lua_Integer)lua_rawlen(L, t);
    for (lua_Integer i = 1; i <= n; ++i)
    {
        lua_rawgeti(L, t, (int)i);
        arr.items.push_back(luaGuessValue(L, lua_gettop(L), depth + 1));
        lua_pop(L, 1);
    }
    luaUnifyNumbers(arr.items);
    // An EMPTY table has no element to read a type off. Float is the engine's
    // own default everywhere else a type is missing, so it is the answer here.
    arr.type = arr.items.empty() ? P::Float : arr.items.front().type;
    return arr;
}

// Collect stack slots `from`..top as the call's arguments.
static std::vector<HorizonCode::Value> luaVarargs(lua_State* L, int from)
{
    std::vector<HorizonCode::Value> out;
    const int top = lua_gettop(L);
    for (int i = from; i <= top; ++i) out.push_back(luaGuessValue(L, i, 0));
    return out;
}

// A handle argument: its object (Engine.Entity, Engine.Player …) or the bare id.
static lua_Integer luaHandleArg(lua_State* L, int idx)
{
    if (!lua_istable(L, idx)) return luaL_checkinteger(L, idx);
    lua_getfield(L, idx, "id");
    const lua_Integer id = lua_tointeger(L, -1);
    lua_pop(L, 1);
    return id;
}

// Engine.Net.Rpc.callServer(entity, "fn", …)
static int lua_net_callServer(lua_State* L)
{
    HE::impl::Ctx c = apiCtx(L);
    const int entity = static_cast<int>(luaHandleArg(L, 1));
    const char* fn   = luaL_checkstring(L, 2);
    lua_pushboolean(L, HE::impl::net::callServer(c, entity, fn, luaVarargs(L, 3)) ? 1 : 0);
    return 1;
}

// Engine.Net.Rpc.callClient(player, entity, "fn", …)
static int lua_net_callClient(lua_State* L)
{
    HE::impl::Ctx c = apiCtx(L);
    const int player = HE::impl::net::rosterOf(c, static_cast<uint32_t>(luaHandleArg(L, 1)));
    const int entity = static_cast<int>(luaHandleArg(L, 2));
    const char* fn   = luaL_checkstring(L, 3);
    lua_pushboolean(L, HE::impl::net::callClient(c, player, entity, fn, luaVarargs(L, 4)) ? 1 : 0);
    return 1;
}

// Engine.Net.Rpc.callAllClients(entity, "fn", …)
static int lua_net_callAllClients(lua_State* L)
{
    HE::impl::Ctx c = apiCtx(L);
    const int entity = static_cast<int>(luaHandleArg(L, 1));
    const char* fn   = luaL_checkstring(L, 2);
    lua_pushboolean(L, HE::impl::net::callAllClients(c, entity, fn, luaVarargs(L, 3)) ? 1 : 0);
    return 1;
}

// Engine.Net.Replication.declareVariable(entity, "name", initial, notify): the
// one function C++'s overloads are; the type is the initial value's.
static int lua_net_declareVariable(lua_State* L)
{
    HE::impl::Ctx c = apiCtx(L);
    const int entity = static_cast<int>(luaHandleArg(L, 1));
    const char* name = luaL_checkstring(L, 2);
    const HorizonCode::Value v = luaGuessValue(L, 3, 0);
    lua_pushboolean(L, HE::impl::net::declareVarValue(c, entity, name, v, lua_toboolean(L, 4) != 0) ? 1 : 0);
    return 1;
}

// Engine.Net.Replication.setVariable(entity, "name", value)
static int lua_net_setVariable(lua_State* L)
{
    HE::impl::Ctx c = apiCtx(L);
    const int entity = static_cast<int>(luaHandleArg(L, 1));
    const char* name = luaL_checkstring(L, 2);
    lua_pushboolean(L, HE::impl::net::setVarValue(c, entity, name, luaGuessValue(L, 3, 0)) ? 1 : 0);
    return 1;
}

// Engine.Net.Replication.variable(entity, "name"): whatever type it was declared
// with; nil when it is not declared.
static int lua_net_variable(lua_State* L)
{
    HE::impl::Ctx c = apiCtx(L);
    const int entity = static_cast<int>(luaHandleArg(L, 1));
    const HorizonCode::Value v = HE::impl::net::varValue(c, entity, luaL_checkstring(L, 2));
    switch (v.type)
    {
        case HorizonCode::PinType::Bool:   lua_pushboolean(L, v.b ? 1 : 0); return 1;
        case HorizonCode::PinType::Int:    lua_pushinteger(L, v.i); return 1;
        case HorizonCode::PinType::Float:  lua_pushnumber(L, v.f); return 1;
        case HorizonCode::PinType::String: lua_pushlstring(L, v.s.data(), v.s.size()); return 1;
        case HorizonCode::PinType::Vec3:
            lua_getglobal(L, "Engine");
            lua_getfield(L, -1, "Vec3");
            lua_getfield(L, -1, "new");
            lua_pushnumber(L, v.v3.x); lua_pushnumber(L, v.v3.y); lua_pushnumber(L, v.v3.z);
            lua_call(L, 3, 1);
            lua_replace(L, -3);
            lua_pop(L, 1);
            return 1;
        default: lua_pushnil(L); return 1;
    }
}

// ── Storage.Database in Lua: tables, not JSON text (Storage.md) ──────────────
// A Lua table is an array when its keys are exactly 1..n (an empty one too: a
// query's params and a result with no rows are both lists).
static nlohmann::json luaToJson(lua_State* L, int idx, int depth = 0)
{
    idx = lua_absindex(L, idx);
    switch (lua_type(L, idx))
    {
        case LUA_TBOOLEAN: return lua_toboolean(L, idx) != 0;
        case LUA_TNUMBER:
            if (lua_isinteger(L, idx)) return static_cast<long long>(lua_tointeger(L, idx));
            return lua_tonumber(L, idx);
        case LUA_TSTRING: return std::string(lua_tostring(L, idx));
        case LUA_TTABLE:
        {
            if (depth > 32) return nullptr;   // a table that holds itself
            const lua_Integer n = static_cast<lua_Integer>(lua_rawlen(L, idx));
            lua_Integer keys = 0;
            lua_pushnil(L);
            while (lua_next(L, idx)) { ++keys; lua_pop(L, 1); }
            if (keys == n)
            {
                nlohmann::json a = nlohmann::json::array();
                for (lua_Integer i = 1; i <= n; ++i)
                {
                    lua_rawgeti(L, idx, i);
                    a.push_back(luaToJson(L, -1, depth + 1));
                    lua_pop(L, 1);
                }
                return a;
            }
            nlohmann::json o = nlohmann::json::object();
            lua_pushnil(L);
            while (lua_next(L, idx))
            {
                lua_pushvalue(L, -2);   // tostring on a copy: lua_next needs the key as it was
                const char* k = lua_tostring(L, -1);
                o[k ? k : ""] = luaToJson(L, -2, depth + 1);
                lua_pop(L, 2);
            }
            return o;
        }
        default: return nullptr;
    }
}

static void luaPushJson(lua_State* L, const nlohmann::json& j)
{
    if (j.is_boolean())               lua_pushboolean(L, j.get<bool>() ? 1 : 0);
    else if (j.is_number_integer())   lua_pushinteger(L, static_cast<lua_Integer>(j.get<long long>()));
    else if (j.is_number())           lua_pushnumber(L, j.get<double>());
    else if (j.is_string())           lua_pushstring(L, j.get_ref<const std::string&>().c_str());
    else if (j.is_array())
    {
        lua_createtable(L, static_cast<int>(j.size()), 0);
        lua_Integer i = 1;
        for (const nlohmann::json& e : j) { luaPushJson(L, e); lua_rawseti(L, -2, i++); }
    }
    else if (j.is_object())
    {
        lua_createtable(L, 0, static_cast<int>(j.size()));
        for (auto it = j.begin(); it != j.end(); ++it) { luaPushJson(L, it.value()); lua_setfield(L, -2, it.key().c_str()); }
    }
    else lua_pushnil(L);   // SQL NULL, a BLOB
}

// `params` as a table (or the JSON text C++ and HorizonCode pass; nil = none).
static std::string luaParams(lua_State* L, int idx)
{
    if (lua_isnoneornil(L, idx)) return "[]";
    if (lua_type(L, idx) == LUA_TSTRING) return lua_tostring(L, idx);
    return luaToJson(L, idx).dump();
}

// Engine.Storage.Database.Connection.execute(db, sql, params)
static int lua_db_execute(lua_State* L)
{
    HE::impl::Ctx c = apiCtx(L);
    const int db = static_cast<int>(luaHandleArg(L, 1));
    lua_pushboolean(L, HE::impl::db::exec(c, db, luaL_checkstring(L, 2), luaParams(L, 3)) ? 1 : 0);
    return 1;
}

// Engine.Storage.Database.Connection.query(db, sql, params): a list of row tables.
static int lua_db_query(lua_State* L)
{
    HE::impl::Ctx c = apiCtx(L);
    const int db = static_cast<int>(luaHandleArg(L, 1));
    const std::string rows = HE::impl::db::query(c, db, luaL_checkstring(L, 2), luaParams(L, 3));
    const nlohmann::json j = nlohmann::json::parse(rows, nullptr, false);
    luaPushJson(L, j.is_discarded() ? nlohmann::json::array() : j);
    return 1;
}

// ── The public engine API: Engine.<Module>.<Submodule>.<fn> (Thema 360) ──────
// Spelled exactly like C++ (Engine::Rendering::DLSS::Upscaling::setMode). Every
// registry row whose id is such a path lands here, and every engine enum
// (key "engine:<path>.<Name>") as Engine.<path>.<Name>.<Entry>. No allow-list:
// the public API is public in every language.
static void luaWalkPath(lua_State* L, const std::string& path)   // [root] → [root, table]
{
    lua_pushvalue(L, -1);
    size_t start = 0;
    while (start < path.size())
    {
        const size_t dot = path.find('.', start);
        const std::string seg = path.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        lua_getfield(L, -1, seg.c_str());
        if (!lua_istable(L, -1))
        {
            lua_pop(L, 1);
            lua_newtable(L);
            lua_pushvalue(L, -1);
            lua_setfield(L, -3, seg.c_str());
        }
        lua_remove(L, -2);
        if (dot == std::string::npos) break;
        start = dot + 1;
    }
}

static void registerEngineApi(lua_State* L)
{
    lua_getglobal(L, "Engine");
    if (!lua_istable(L, -1))
    {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, -1);
        lua_setglobal(L, "Engine");
    }                                                      // [Engine]
    for (const HE::impl::ApiFn& fn : HE::impl::registry())
    {
        if (!HE::impl::isEngineApiId(fn.id)) continue;
        const std::string id = fn.id;
        const auto dot = id.rfind('.');
        if (dot == std::string::npos) continue;
        luaWalkPath(L, id.substr(0, dot));                 // [Engine, sub]
        lua_pushlightuserdata(L, const_cast<HE::impl::ApiFn*>(&fn));
        lua_pushcclosure(L, lua_engine_dispatch, 1);
        lua_setfield(L, -2, id.substr(dot + 1).c_str());
        lua_pop(L, 1);                                     // [Engine]
    }
    // AFTER the rows, so these replace their generic closures: a remote call's
    // arguments are whatever the called function takes (the rows declare none),
    // and a script's replicated variable has the one dynamic form C++'s
    // overloads are. The typed rows stay, for graphs and for explicit typing.
    {
        struct Hand { const char* path; const char* name; lua_CFunction fn; };
        static const Hand kHand[] = {
            { "Net.Rpc", "callServer", lua_net_callServer },
            { "Net.Rpc", "callClient", lua_net_callClient },
            { "Net.Rpc", "callAllClients", lua_net_callAllClients },
            { "Net.Replication", "declareVariable", lua_net_declareVariable },
            { "Net.Replication", "setVariable", lua_net_setVariable },
            { "Net.Replication", "variable", lua_net_variable },
            // A query's rows and params are tables in Lua (Storage.md).
            { "Storage.Database.Connection", "execute", lua_db_execute },
            { "Storage.Database.Connection", "query", lua_db_query },
        };
        for (const Hand& h : kHand)
        {
            luaWalkPath(L, h.path);                        // [Engine, sub]
            lua_pushcfunction(L, h.fn);
            lua_setfield(L, -2, h.name);
            lua_pop(L, 1);                                 // [Engine]
        }
    }
    // Engine.Vec3, then the handles (HE::impl::engineHandles): Engine.Entity is the
    // object a script holds for an entity. Its own submodule's rows
    // (World.Entity.isValid …) are methods; every other submodule whose rows take
    // it first is a view, as in C++: e:transform():forward() ==
    // Engine.World.Transform.forward(e).
    {
        std::string src =
            "local V = Engine.Vec3 or {}\n"
            "Engine.Vec3 = V\n"
            // v[1] v[2] v[3] read x y z: the {x, y, z} array an event handed out
            // before its vectors were Engine.Vec3 is read the same way.
            "local axes3 = { 'x', 'y', 'z' }\n"
            "V.__index = function(t, k) local a = axes3[k]; if a then return rawget(t, a) end; return V[k] end\n"
            "function V.new(x, y, z) return setmetatable({ x = x or 0, y = y or 0, z = z or 0 }, V) end\n"
            "setmetatable(V, { __call = function(_, x, y, z) return V.new(x, y, z) end })\n"
            "local function num(a) return type(a) == 'number' end\n"
            "V.__add = function(a, b) return V.new(a.x + b.x, a.y + b.y, a.z + b.z) end\n"
            "V.__sub = function(a, b) return V.new(a.x - b.x, a.y - b.y, a.z - b.z) end\n"
            "V.__mul = function(a, b)\n"
            "  if num(a) then return V.new(a * b.x, a * b.y, a * b.z) end\n"
            "  if num(b) then return V.new(a.x * b, a.y * b, a.z * b) end\n"
            "  return V.new(a.x * b.x, a.y * b.y, a.z * b.z)\n"
            "end\n"
            "V.__div = function(a, b) return V.new(a.x / b, a.y / b, a.z / b) end\n"
            "V.__unm = function(a) return V.new(-a.x, -a.y, -a.z) end\n"
            "V.__eq = function(a, b) return a.x == b.x and a.y == b.y and a.z == b.z end\n"
            "V.__tostring = function(a) return string.format('Vec3(%g, %g, %g)', a.x, a.y, a.z) end\n"
            "function V:length() return math.sqrt(self.x * self.x + self.y * self.y + self.z * self.z) end\n"
            "function V:dot(b) return self.x * b.x + self.y * b.y + self.z * b.z end\n"
            "function V:cross(b) return V.new(self.y * b.z - self.z * b.y, self.z * b.x - self.x * b.z, self.x * b.y - self.y * b.x) end\n"
            "function V:normalized() local l = self:length(); if l == 0 then return V.new() end; return self / l end\n"
            // Engine.Vec2: a horizontal position (World.Water's x, z) or a screen
            // point, as the public API hands it out and takes it.
            "local V2 = Engine.Vec2 or {}\n"
            "Engine.Vec2 = V2\n"
            "local axes2 = { 'x', 'y' }\n"
            "V2.__index = function(t, k) local a = axes2[k]; if a then return rawget(t, a) end; return V2[k] end\n"
            "function V2.new(x, y) return setmetatable({ x = x or 0, y = y or 0 }, V2) end\n"
            "setmetatable(V2, { __call = function(_, x, y) return V2.new(x, y) end })\n"
            "V2.__add = function(a, b) return V2.new(a.x + b.x, a.y + b.y) end\n"
            "V2.__sub = function(a, b) return V2.new(a.x - b.x, a.y - b.y) end\n"
            "V2.__mul = function(a, b)\n"
            "  if num(a) then return V2.new(a * b.x, a * b.y) end\n"
            "  if num(b) then return V2.new(a.x * b, a.y * b) end\n"
            "  return V2.new(a.x * b.x, a.y * b.y)\n"
            "end\n"
            "V2.__div = function(a, b) return V2.new(a.x / b, a.y / b) end\n"
            "V2.__unm = function(a) return V2.new(-a.x, -a.y) end\n"
            "V2.__eq = function(a, b) return a.x == b.x and a.y == b.y end\n"
            "V2.__tostring = function(a) return string.format('Vec2(%g, %g)', a.x, a.y) end\n"
            "function V2:length() return math.sqrt(self.x * self.x + self.y * self.y) end\n"
            "function V2:dot(b) return self.x * b.x + self.y * b.y end\n"
            "function V2:normalized() local l = self:length(); if l == 0 then return V2.new() end; return self / l end\n"
            // One view may span several submodules (e:net() = Net.Replication + Net.Rpc).
            "local function view(owner, ...)\n"
            "  local modules = { ... }\n"
            "  return setmetatable({}, { __index = function(_, k)\n"
            "    for _, module in ipairs(modules) do\n"
            "      local f = module[k]\n"
            "      if f ~= nil then return function(_, ...) return f(owner, ...) end end\n"
            "    end\n"
            "    return nil\n"
            "  end })\n"
            "end\n";
        for (const HE::impl::EngineHandle& h : HE::impl::engineHandles())
        {
            const std::string H = h.name;
            src += "do\n"
                   "  local E = Engine." + H + " or {}\n"
                   "  Engine." + H + " = E\n"
                   "  E.__index = E\n"
                   "  E.__eq = function(a, b) return a.id == b.id end\n"
                   "  E.__tostring = function(a) return '" + H + "(' .. tostring(a.id) .. ')' end\n"
                   "  function E.new(id) return setmetatable({ id = id }, E) end\n";
            // view member → the submodules it holds, in registry order.
            std::vector<std::pair<std::string, std::vector<std::string>>> views;
            for (const HE::impl::ApiFn& fn : HE::impl::registry())
            {
                const HE::impl::HandleRole role = HE::impl::handleRoleOf(fn);
                if (role.handle != &h || role.form == HE::impl::HandleForm::None) continue;
                const std::string id = fn.id;
                const std::string path = id.substr(0, id.rfind('.'));
                if (role.form == HE::impl::HandleForm::Method)
                {
                    src += "  E." + role.name + " = function(self, ...) return Engine." + id + "(self, ...) end\n";
                    continue;
                }
                auto v = std::find_if(views.begin(), views.end(), [&](const auto& x){ return x.first == role.name; });
                if (v == views.end()) v = views.insert(views.end(), { role.name, {} });
                if (std::find(v->second.begin(), v->second.end(), path) == v->second.end()) v->second.push_back(path);
            }
            for (const auto& [method, paths] : views)
            {
                src += "  E." + method + " = function(self) return view(self";
                for (const std::string& p : paths) src += ", Engine." + p;
                src += ") end\n";
            }
            // The second doors (EngineHandle::aliases): the handle goes in as the
            // row's argument handleArg (body:wetCellCount(terrain) has it second).
            auto aliasFn = [](const HE::impl::EngineHandleAlias& a, const std::string& owner)
            {
                const std::string call = std::string("Engine.") + a.rowId;
                if (a.handleArg == 0) return "function(_, ...) return " + call + "(" + owner + ", ...) end";
                const std::string k = std::to_string(a.handleArg + 1);
                return "function(_, ...) local a, n = { ... }, select('#', ...)\n"
                       "    for i = n, " + k + ", -1 do a[i + 1] = a[i] end\n"
                       "    a[" + k + "] = " + owner + "\n"
                       "    return " + call + "(table.unpack(a, 1, math.max(n + 1, " + k + "))) end";
            };
            std::vector<std::pair<std::string, std::string>> aliasViews;   // view -> its table's fields
            for (const HE::impl::EngineHandleAlias& a : h.aliases)
            {
                if (!*a.view) { src += "  E." + std::string(a.name) + " = " + aliasFn(a, "_") + "\n"; continue; }
                auto v = std::find_if(aliasViews.begin(), aliasViews.end(), [&](const auto& x){ return x.first == a.view; });
                if (v == aliasViews.end()) v = aliasViews.insert(aliasViews.end(), { a.view, {} });
                v->second += "    " + std::string(a.name) + " = " + aliasFn(a, "self") + ",\n";
            }
            for (const auto& [view, fields] : aliasViews)
                src += "  E." + view + " = function(self) return {\n" + fields + "  } end\n";
            src += "end\n";
        }
        // e:net():callClient(player, fn, …): the one view call whose entity is not
        // the first argument (Rpc.callClient takes the player first).
        src += "do\n"
               "  local netView = Engine.Entity.net\n"
               "  if netView then\n"
               "    Engine.Entity.net = function(self)\n"
               "      local v = netView(self)\n"
               "      return setmetatable({ callClient = function(_, player, ...)\n"
               "        return Engine.Net.Rpc.callClient(player, self, ...) end }, { __index = v })\n"
               "    end\n"
               "  end\n"
               "end\n";
        // Engine.Audio.AudioBus("Music"): the constructor (Audio.md); the bus is its name.
        src += "do\n"
               "  local B = Engine.Audio and Engine.Audio.AudioBus\n"
               "  if B then setmetatable(B, { __call = function(_, name) return B.AudioBus(name) end }) end\n"
               "end\n";
        // A query's hit is ONE Engine.Physics.Query.RaycastHit table, fields as in
        // C++ (Physics.md), hit=false on a miss; raycastAll a list of them. The rows
        // keep their six pins (five lists) for HorizonCode.
        src += "do\n"
               "  local Q = Engine.Physics and Engine.Physics.Query\n"
               "  if Q then\n"
               "    local function hitOf(hit, e, p, n, d, l)\n"
               "      return { hit = hit, entity = e, point = p, normal = n, distance = d, layer = l }\n"
               "    end\n"
               "    Q.RaycastHit = function(t) t = t or {}\n"
               "      return hitOf(t.hit or false, t.entity or Engine.Entity.new(0), t.point or Engine.Vec3.new(0, 0, 0),\n"
               "                   t.normal or Engine.Vec3.new(0, 0, 0), t.distance or 0, t.layer or 0) end\n"
               "    for _, name in ipairs({ 'raycast', 'sphereCast', 'boxCast', 'capsuleCast' }) do\n"
               "      local f = Q[name]\n"
               "      if f then Q[name] = function(...) return hitOf(f(...)) end end\n"
               "    end\n"
               "    local all = Q.raycastAll\n"
               "    if all then Q.raycastAll = function(...)\n"
               "      local es, ps, ns, ds, ls = all(...)\n"
               "      local out = {}\n"
               "      for i = 1, #es do\n"
               "        local p, n = ps[i], ns[i]\n"
               "        out[i] = hitOf(true, Engine.Entity.new(es[i]), Engine.Vec3.new(p[1], p[2], p[3]),\n"
               "                       Engine.Vec3.new(n[1], n[2], n[3]), ds[i], ls[i])\n"
               "      end\n"
               "      return out\n"
               "    end end\n"
               "  end\n"
               "end\n";
        // Process.run answers ONE Engine.Platform.Process.ProcessResult table
        // {ok, exitCode, out, err}, as C++ (Platform.md); the row keeps four pins.
        src += "do\n"
               "  local P = Engine.Platform and Engine.Platform.Process\n"
               "  if P and P.run then\n"
               "    local run = P.run\n"
               "    P.ProcessResult = function(t) t = t or {}\n"
               "      return { ok = t.ok or false, exitCode = t.exitCode or -1, out = t.out or '', err = t.err or '' } end\n"
               "    P.run = function(...)\n"
               "      local ok, code, out, err = run(...)\n"
               "      return { ok = ok, exitCode = code, out = out, err = err }\n"
               "    end\n"
               "  end\n"
               "end\n";
        // Scripting.md: the base a script table may take its defaults from (a
        // script is a plain table in Lua; self.entity is set per instance).
        // Core.md "Handles": Engine.Json(text), a JSON document with Core.Json's
        // functions as methods; Scripting.HorizonCode.variable answers one.
        // Core.Value: a watched variable's old/new value with a fallback for
        // another type, as C++'s Engine::Core::Value reads it.
        src += "do\n"
               "  Engine.Scripting = Engine.Scripting or {}\n"
               "  Engine.Scripting.Behavior = Engine.Scripting.Behavior or {}\n"
               "  local CJ = Engine.Core and Engine.Core.Json\n"
               "  local J = {}\n"
               "  J.__index = J\n"
               "  J.__tostring = function(d) return d.text end\n"
               "  J.__eq = function(a, b) return a.text == b.text end\n"
               "  function J.new(text) return setmetatable({ text = text or '' }, J) end\n"
               "  setmetatable(J, { __call = function(_, text) return J.new(text) end })\n"
               "  function J:isNull() return self.text == '' or self.text == 'null' end\n"
               "  function J:string(p, f) return CJ.string(self.text, p, f or '') end\n"
               "  function J:number(p, f) return CJ.number(self.text, p, f or 0) end\n"
               "  function J:boolean(p, f) return CJ.boolean(self.text, p, f or false) end\n"
               "  function J:has(p) return CJ.has(self.text, p) end\n"
               "  function J:count(p) return CJ.count(self.text, p) end\n"
               "  function J:withString(p, v) return J.new(CJ.withString(self.text, p, v)) end\n"
               "  function J:withNumber(p, v) return J.new(CJ.withNumber(self.text, p, v)) end\n"
               "  function J:withBoolean(p, v) return J.new(CJ.withBoolean(self.text, p, v)) end\n"
               "  Engine.Json = J\n"
               "  local H = Engine.Scripting.HorizonCode\n"
               "  if H and H.variable then\n"
               "    local variable = H.variable\n"
               "    H.variable = function(...) return J.new(variable(...)) end\n"
               "  end\n"
               "  Engine.Core = Engine.Core or {}\n"
               "  Engine.Core.Value = {\n"
               "    number = function(v, f) if type(v) == 'number' then return v end return f or 0 end,\n"
               "    string = function(v, f) if type(v) == 'string' then return v end return f or '' end,\n"
               "    boolean = function(v, f) if type(v) == 'boolean' then return v end return f or false end,\n"
               "  }\n"
               "end\n";
        if (luaL_dostring(L, src.c_str()) != LUA_OK)
        {
            HE_LOG_WARN(Script, "ScriptContext: Engine handle bootstrap failed: %s",
                        lua_isstring(L, -1) ? lua_tostring(L, -1) : "?");
            lua_pop(L, 1);
        }
    }

    // After the rows: building the registry is what registers its enums.
    for (const auto& d : HE::TypeRegistry::instance().enums())
    {
        if (!HE::TypeRegistry::isBuiltin(d.assetPath)) continue;
        const std::string key = d.assetPath.substr(std::strlen(HE::kBuiltinTypePrefix));
        if (key.find('.') == std::string::npos) continue;  // a pre-360 engine enum: Scripting.HorizonCode.enums only
        luaWalkPath(L, key);                               // [Engine, Name]
        for (const auto& e : d.entries)
        {
            lua_pushinteger(L, e.value);
            lua_setfield(L, -2, e.name.c_str());
        }
        lua_pop(L, 1);                                     // [Engine]
    }
    lua_pop(L, 1);                                         // []
}

// ── User-defined types: Engine.Scripting.HorizonCode.enums.<Name>.<Entry> + .structs.<Name>() ──
// Generated from the TypeRegistry at context creation (the registry is complete
// by then: editor = project open, game = the pak's type index). Constructors
// build the boundary-table form documented at luaToStructValue, so a table from
// structs.X() round-trips through any Struct-typed API parameter.
static void registerUserTypes(lua_State* L)
{
    auto& reg = HE::TypeRegistry::instance();
    auto luaStr = [](const std::string& in) {
        std::string out = "\"";
        for (char c : in)
        {
            if (c == '\\' || c == '\"') { out += '\\'; out += c; }
            else if (c == '\n') out += "\\n";
            else out += c;
        }
        out += "\"";
        return out;
    };
    std::function<std::string(const HorizonCode::Value&)> lit =
        [&](const HorizonCode::Value& v) -> std::string {
        using P = HorizonCode::PinType;
        // A MAP constructor emits the same shape luaPushFieldValue does: the
        // pairs plus a `__keys` array carrying the authored order.
        if (v.kind() == HorizonCode::ContainerKind::Map)
        {
            const size_t n = std::min(v.keys.size(), v.items.size());
            if (n == 0) return "{__keys={}}";
            auto scalar = [](HorizonCode::Value x)
            { x.isArray = false; x.container = HorizonCode::ContainerKind::None; return x; };
            std::string t = "{";
            for (size_t i = 0; i < n; ++i)
            {
                if (i) t += ",";
                t += "[" + lit(scalar(v.keys[i])) + "]=" + lit(scalar(v.items[i]));
            }
            t += ",__keys={";
            for (size_t i = 0; i < n; ++i)
            { if (i) t += ","; t += lit(scalar(v.keys[i])); }
            return t + "}}";
        }
        if (v.isArray)
        {
            // The authored slots, not an unconditional empty table (the value
            // arrives already seeded from TypeRegistry::makeDefaultValue).
            if (v.items.empty()) return "{}";
            std::string t = "{";
            for (size_t i = 0; i < v.items.size(); ++i)
            {
                if (i) t += ",";
                HorizonCode::Value item = v.items[i];
                item.isArray = false;
                item.container = HorizonCode::ContainerKind::None;
                t += lit(item);
            }
            return t + "}";
        }
        switch (v.type)
        {
        case P::Bool:   return v.b ? "true" : "false";
        case P::Int:
        case P::Enum:   return std::to_string(v.i);
        case P::Double: { char b[32]; std::snprintf(b, sizeof b, "%.17g", v.d); return std::string(b); }
        case P::String: return luaStr(v.s);
        case P::Vec2:   return "{" + std::to_string(v.v2.x) + "," + std::to_string(v.v2.y) + "}";
        case P::Color:  return "{" + std::to_string(v.col.x) + "," + std::to_string(v.col.y) + ","
                             + std::to_string(v.col.z) + "," + std::to_string(v.col.w) + "}";
        case P::Transform:
            return "{pos={" + std::to_string(v.tpos.x) + "," + std::to_string(v.tpos.y) + "," + std::to_string(v.tpos.z)
                 + "},rot={" + std::to_string(v.trot.x) + "," + std::to_string(v.trot.y) + "," + std::to_string(v.trot.z)
                 + "},scl={" + std::to_string(v.tscl.x) + "," + std::to_string(v.tscl.y) + "," + std::to_string(v.tscl.z) + "}}";
        case P::Struct:
        {
            HE::StructDef def;
            if (!HE::TypeRegistry::instance().getStruct(v.typeName, def)) return "nil";
            std::string t = "{__type=" + luaStr(v.typeName);
            for (size_t i = 0; i < def.fields.size() && i < v.items.size(); ++i)
                t += ",[" + luaStr(def.fields[i].name) + "]=" + lit(v.items[i]);
            t += "}";
            return t;
        }
        case P::Float:
        default:        return std::to_string(v.f);
        }
    };

    // Engine.Scripting.HorizonCode.enums / .structs (Scripting.md).
    std::string src = "Engine = Engine or {}\n"
                      "Engine.Scripting = Engine.Scripting or {}\n"
                      "Engine.Scripting.HorizonCode = Engine.Scripting.HorizonCode or {}\n"
                      "local H = Engine.Scripting.HorizonCode\n"
                      "H.enums = H.enums or {}\n"
                      "H.structs = H.structs or {}\n";
    for (const auto& d : reg.enums())
    {
        src += "H.enums[" + luaStr(d.name) + "] = {";
        for (const auto& e : d.entries)
            src += "[" + luaStr(e.name) + "]=" + std::to_string(e.value) + ",";
        src += "}\n";
    }
    for (const auto& d : reg.structs())
        src += "H.structs[" + luaStr(d.name) + "] = function() return "
             + lit(reg.makeDefaultValue(d.assetPath)) + " end\n";

    if (luaL_dostring(L, src.c_str()) != LUA_OK)
    {
        HE_LOG_WARN(Script, "%s", ("ScriptContext: user-type bootstrap failed: " +
            std::string(lua_isstring(L, -1) ? lua_tostring(L, -1) : "?")).c_str());
        lua_pop(L, 1);
    }
}

// ─── The old root ────────────────────────────────────────────────────────────
// `horizon` was the scripts' root before Thema 360; Engine is the only one now.
// The name stays as a table that says so on any use, instead of a script
// failing later on an unexplained nil.
static int lua_horizonGone(lua_State* L)
{
    return luaL_error(L, "'horizon' is gone: the engine's script root is Engine "
                         "(Engine.<Module>.<Submodule>, e.g. Engine.Core.Log.info)");
}

static void registerRemovedHorizonRoot(lua_State* L)
{
    lua_newtable(L);                                       // [horizon]
    lua_newtable(L);                                       // [horizon, mt]
    for (const char* event : { "__index", "__newindex", "__call" })
    {
        lua_pushcfunction(L, lua_horizonGone);
        lua_setfield(L, -2, event);
    }
    lua_setmetatable(L, -2);                               // [horizon]
    lua_setglobal(L, "horizon");                           // []
}

// ─── ScriptContext ────────────────────────────────────────────────────────────

namespace
{
// ── The Python plugin is loaded once per process and NEVER unloaded ──────────
// This is not laziness, it is a requirement, and it cost a crash to find.
//
// CPython keeps pointers INTO the plugin module: the inittab entry for the
// built-in `horizon` module, its init function, its type objects. The
// interpreter is also deliberately never finalised (Py_Finalize is a
// process-wide door the engine does not close, because a second ScriptContext
// may still want it). Unload the library and the live interpreter is left
// holding addresses in unmapped memory; load it again afterwards and the fresh
// copy sees its own statics reset, tries to register `horizon` a second time,
// and CPython aborts the process with
//   "PyImport_AppendInittab() may not be called after Py_Initialize()".
//
// So the handle outlives every ScriptContext. Backends are still created and
// destroyed per context — only the module stays.
struct PythonPlugin
{
    HE::DynLib        lib;
    HePythonCreateFn  create  = nullptr;
    HePythonDestroyFn destroy = nullptr;
    bool              tried   = false;   // resolution is attempted exactly once
};

PythonPlugin& pythonPlugin()
{
    static PythonPlugin p;
    return p;
}

// Where THIS library sits on disk. The Python plugin is deployed next to
// HorizonScene, and asking the loader where HorizonScene itself came from is
// the only answer that survives every layout we ship: flat beside the
// executable, a macOS .app (libraries in Frameworks/ while SDL_GetBasePath
// points at Resources/), and a developer build tree.
std::filesystem::path thisLibraryDir()
{
#if defined(_WIN32)
    HMODULE mod = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS
                                | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&thisLibraryDir), &mod))
        return {};
    wchar_t buf[MAX_PATH]{};
    if (GetModuleFileNameW(mod, buf, MAX_PATH) == 0) return {};
    return std::filesystem::path(buf).parent_path();
#else
    Dl_info info{};
    if (dladdr(reinterpret_cast<const void*>(&thisLibraryDir), &info) == 0 || !info.dli_fname)
        return {};
    return std::filesystem::path(info.dli_fname).parent_path();
#endif
}
} // namespace

ScriptContext::ScriptContext(HorizonWorld& world)
    : m_world(&world)
{
    registerHorizonApi();
    loadPythonPlugin();
}

void ScriptContext::loadPythonPlugin()
{
    PythonPlugin& plugin = pythonPlugin();

    // Resolve once per process; every later ScriptContext reuses the answer,
    // including the answer "there is no plugin".
    if (!plugin.tried)
    {
        plugin.tried = true;

        const std::filesystem::path dir = thisLibraryDir();
        if (dir.empty())
        {
            HE_LOG_WARN(Script, "%s", "Could not determine the engine library directory — "
                                      "Python scripting unavailable");
        }
        else
        {
            const std::filesystem::path lib = dir / HE::PythonPlugin::fileName();
            std::error_code ec;
            if (!std::filesystem::exists(lib, ec) || ec)
            {
                // Not a failure. A build without CPython, and every exported
                // game whose project does not use Python, has no plugin here.
                HE_LOG_INFO(Script, "No Python plugin at %s — Lua only", lib.string().c_str());
            }
            else if (!plugin.lib.load(lib))
            {
                // From here on every exit IS a failure and says so. The
                // distinction matters: "this project has no Python" and "Python
                // is here but broken" used to look identical from the outside,
                // and only the second one is a bug report.
                HE_LOG_ERROR(Script, "Python plugin present but failed to load: %s — usually "
                                     "a missing libpython beside it, or an architecture "
                                     "mismatch", lib.string().c_str());
            }
            else
            {
                plugin.create = reinterpret_cast<HePythonCreateFn>(
                    plugin.lib.getSymbol(HE::PythonPlugin::kCreateSymbol));
                plugin.destroy = reinterpret_cast<HePythonDestroyFn>(
                    plugin.lib.getSymbol(HE::PythonPlugin::kDestroySymbol));
                if (!plugin.create || !plugin.destroy)
                {
                    HE_LOG_ERROR(Script, "Python plugin %s is missing its entry points — "
                                         "stale or mismatched build",
                                 lib.filename().string().c_str());
                    plugin.create  = nullptr;
                    plugin.destroy = nullptr;
                    // Deliberately NOT unloaded — see the note above. Nothing
                    // ran, but keeping one rule is simpler than two.
                }
                else
                {
                    HE_LOG_INFO(Script, "Python plugin loaded from %s",
                                lib.filename().string().c_str());
                }
            }
        }
    }

    if (!plugin.create) return;   // no Python in this process; Lua only

    IScriptBackend* backend = plugin.create(m_world);
    if (!backend)
    {
        HE_LOG_ERROR(Script, "%s", "Python plugin loaded but the interpreter would not start");
        return;
    }
    m_py = std::unique_ptr<IScriptBackend, PyBackendDeleter>(
        backend, PyBackendDeleter{plugin.destroy});
}

void ScriptContext::registerHorizonApi()
{
    lua_State* L = m_engine.state();

    // Store world pointer in Lua registry
    lua_pushlightuserdata(L, m_world);
    lua_setfield(L, LUA_REGISTRYINDEX, kWorldKey);

    // Physics starts as null; updated via setPhysicsWorld()
    lua_pushlightuserdata(L, nullptr);
    lua_setfield(L, LUA_REGISTRYINDEX, kPhysicsKey);

    // Content manager starts as null; updated via setContentManager()
    lua_pushlightuserdata(L, nullptr);
    lua_setfield(L, LUA_REGISTRYINDEX, kContentKey);

    // The quit hook is registered as the ADDRESS of the member, once: the member
    // outlives this state, so setQuitHandler only has to assign it.
    lua_pushlightuserdata(L, &m_quitHandler);
    lua_setfield(L, LUA_REGISTRYINDEX, kQuitKey);

    registerRemovedHorizonRoot(L);
    registerEngineApi(L);
    registerUserTypes(L);
}

void ScriptContext::setPhysicsWorld(PhysicsWorld* pw)
{
    m_physicsWorld = pw;
    lua_State* L = m_engine.state();
    lua_pushlightuserdata(L, pw);
    lua_setfield(L, LUA_REGISTRYINDEX, kPhysicsKey);

    if (m_py) m_py->setPhysicsWorld(pw);
}

void ScriptContext::setContentManager(ContentManager* cm)
{
    m_contentManager = cm;
    lua_State* L = m_engine.state();
    lua_pushlightuserdata(L, cm);
    lua_setfield(L, LUA_REGISTRYINDEX, kContentKey);

    if (m_py) m_py->setContentManager(cm);
}

// The published copy of the active context's quit handler. It sits at file scope
// because its reader is in ANOTHER module — the CPython plugin, which has no
// ScriptContext to ask and reaches it through hostQuitHandler() below.
static std::function<void()> s_hostQuitHandler;
// Who published it, so a context that dies clears only its own handler and never
// a newer context's.
static const ScriptContext* s_quitPublisher = nullptr;

const std::function<void()>& ScriptContext::hostQuitHandler() { return s_hostQuitHandler; }

// The active context's host services, published for the same reason and in the
// same shape as the quit handler above: the reader is in ANOTHER module — the
// CPython plugin, which has no ScriptContext to ask — and the Lua side reads it
// here too, so both languages get one source instead of one of them going
// without. Everything in it is a raw pointer into the HOST, which is why the
// publisher is tracked and withdrawn (see the destructor): these outlive a
// context only until its session ends, and a pointer to a destroyed EntityHost
// is worse than a null one.
static ScriptContext::HostServices s_hostServices;
static const ScriptContext*        s_servicesPublisher = nullptr;

const ScriptContext::HostServices& ScriptContext::hostServices() { return s_hostServices; }

ScriptContext::~ScriptContext()
{
    if (s_quitPublisher == this)
    {
        s_hostQuitHandler = nullptr;
        s_quitPublisher   = nullptr;
    }
    // Same withdrawal, same reason: a context that dies clears only its OWN
    // publication and never a newer context's. This is what keeps a scene switch
    // or a play stop from leaving audio/entity-host/runtime pointers aimed at
    // freed hosts. It also runs BEFORE m_py is destroyed (destructor body, then
    // members), so a Python finalizer firing during that teardown builds a Ctx
    // with those services already null — the same protection ~PyScriptBackend
    // gives itself by nulling g_physics.
    if (s_servicesPublisher == this)
    {
        dropScriptWatches(s_hostServices.runtime);
        s_hostServices      = {};
        s_servicesPublisher = nullptr;
    }
}

void ScriptContext::dropScriptWatches(HorizonCode::Runtime* runtime)
{
    // Every watchVariable of this context's scripts sits in the runtime
    // under a script token (HE::impl::hc::scriptToken). The runtime outlives the
    // context — the Game Instance's lives for the whole application — so a
    // context that lets go of it takes its subscriptions along; otherwise the
    // next scene's script on an entity of the same number would hear them.
    if (runtime) runtime->unwatchIf(HE::impl::hc::isScriptToken);
}

void ScriptContext::setHostServices(HostServices s)
{
    if (s_servicesPublisher == this && s_hostServices.runtime != s.runtime)
        dropScriptWatches(s_hostServices.runtime);
    s_hostServices      = std::move(s);
    s_servicesPublisher = this;
}

void ScriptContext::setQuitHandler(std::function<void()> fn)
{
    m_quitHandler = std::move(fn);
    // Lua already sees the member through the registry pointer. Python cannot:
    // its backend is a separate library that builds its own Ctx, so the handler
    // is published where that module can read it — one source for both, instead
    // of quit working in one language and not the other.
    s_hostQuitHandler = m_quitHandler;
    s_quitPublisher   = this;
}

// ─── Backend routing ───────────────────────────────────────────────────────────

IScriptBackend* ScriptContext::backendForId(InstanceId id)
{
    if (langOf(id) == HE::ScriptLanguage::Python && m_py) return m_py.get();
    return &m_engine;
}

IScriptBackend* ScriptContext::backendForName(const std::string& name)
{
    if (m_py && m_py->isScriptLoaded(name)) return m_py.get();
    return &m_engine;
}

// ─── Script diagnostics ──────────────────────────────────────────────────────
// ScriptContext is the single funnel every Lua/Python/HorizonCode call passes
// through, and until now a failing script just returned false: the error text
// sat in lastError() and nobody read it, so a typo in onUpdate() looked exactly
// like "the script does nothing". Everything below reports through the log.
namespace
{
	HE::Log::Cat catFor(HE::ScriptLanguage lang)
	{
		return lang == HE::ScriptLanguage::Python ? HE::Log::Cat::Python
		                                          : HE::Log::Cat::Lua;
	}

	const char* langName(HE::ScriptLanguage lang)
	{
		switch (lang)
		{
		case HE::ScriptLanguage::Python: return "Python";
		case HE::ScriptLanguage::Lua:    return "Lua";
		default:                         return "unknown";
		}
	}
}

bool ScriptContext::loadScript(const std::string& name, const std::string& source,
                               HE::ScriptLanguage lang)
{
    if (lang == HE::ScriptLanguage::Python)
    {
        if (!m_py)
        {
            m_lastBackend = &m_engine;
            HE_LOG_ERROR(Python, "Cannot load script '%s': this build has no Python backend",
                         name.c_str());
            return false;
        }
        m_lastBackend = m_py.get();
        if (!m_py->loadScript(name, source))
        {
            HE_LOG_ERROR(Python, "Compile error in script '%s': %s",
                         name.c_str(), m_py->lastError().c_str());
            return false;
        }
        HE_LOG_DEBUG(Python, "Loaded script '%s' (%zu bytes)", name.c_str(), source.size());
        return true;
    }
    m_lastBackend = &m_engine;
    if (!m_engine.loadScript(name, source))
    {
        HE_LOG_ERROR(Lua, "Compile error in script '%s': %s",
                     name.c_str(), m_engine.lastError().c_str());
        return false;
    }
    HE_LOG_DEBUG(Lua, "Loaded script '%s' (%zu bytes)", name.c_str(), source.size());
    return true;
}

ScriptEngine::InstanceId ScriptContext::createInstance(const std::string& scriptName,
                                                        entt::entity       entity)
{
    IScriptBackend* backend = backendForName(scriptName);
    const HE::ScriptLanguage lang = (backend == m_py.get()) ? HE::ScriptLanguage::Python
                                                        : HE::ScriptLanguage::Lua;
    return createInstance(scriptName, entity, lang);
}

ScriptEngine::InstanceId ScriptContext::createInstance(const std::string& scriptName,
                                                        entt::entity       entity,
                                                        HE::ScriptLanguage     lang)
{
    IScriptBackend* backend = (lang == HE::ScriptLanguage::Python)
                                  ? static_cast<IScriptBackend*>(m_py.get())
                                  : &m_engine;
    if (!backend)
    {
        HE_LOG_ERROR(Script, "Cannot instantiate '%s' on entity %u: this build has no "
                             "Python backend", scriptName.c_str(), static_cast<uint32_t>(entity));
        return IScriptBackend::kInvalidInstance; // Python requested, unavailable
    }
    m_lastBackend = backend;
    // The entity binding (self.entity) is set by the backend.
    const InstanceId raw = backend->createInstance(scriptName, static_cast<uint32_t>(entity));
    if (raw == IScriptBackend::kInvalidInstance)
    {
        HE_LOG(Script, Error, "Failed to instantiate %s script '%s' on entity %u: %s",
               langName(lang), scriptName.c_str(), static_cast<uint32_t>(entity),
               backend->lastError().c_str());
        return IScriptBackend::kInvalidInstance;
    }
    HE_LOG_TRACE(Script, "Instantiated %s script '%s' on entity %u",
                 langName(lang), scriptName.c_str(), static_cast<uint32_t>(entity));
    return tagId(raw, lang);
}

void ScriptContext::destroyInstance(ScriptEngine::InstanceId id)
{
    backendForId(id)->destroyInstance(rawId(id));
    // Its report cooldowns go with it: a session that spawns and destroys
    // failing instances for hours must not keep a row for each of them.
    for (auto it = m_callbackReportNext.begin(); it != m_callbackReportNext.end(); )
        it = (it->first.id == id) ? m_callbackReportNext.erase(it) : std::next(it);
}

// ─── Bulk start of a scene's ECS scripts ──────────────────────────────────────

ScriptEngine::InstanceId ScriptContext::startEntityScript(entt::entity entity, ContentManager& cm)
{
    if (!m_world) return ScriptEngine::kInvalidInstance;
    auto& reg = m_world->registry();
    if (!reg.valid(entity)) return ScriptEngine::kInvalidInstance;
    auto* sc = reg.try_get<ScriptComponent>(entity);
    if (!sc || !sc->enabled) return ScriptEngine::kInvalidInstance;

    // A packaged game starts its scripts while the scene's assets still stream, and nobody tries
    // again later. First of all: the type below is only known for an asset that is resident.
    cm.ensureResident(sc->scriptAssetId);

    // The same component slot also carries HorizonCode CLASSES, which EntityHost
    // runs. Quietly not ours — every entity in the world is offered to both, and
    // the split is the referenced asset's TYPE. Without this the error below
    // would fire for every scripted-in-HorizonCode entity in the scene.
    if (cm.assetType(sc->scriptAssetId) == HE::AssetType::HorizonCodeClass)
        return ScriptEngine::kInvalidInstance;

    // "My script isn't running" is nearly always one of the two cases below: the
    // component points at an asset that is gone, or at one that is empty. Both
    // used to be a silent early return.
    const ScriptAsset* asset = cm.getScript(sc->scriptAssetId);
    if (!asset)
    {
        HE_LOG_ERROR(Script, "Entity %u: script asset %016llx%016llx referenced by '%s' was "
                             "not found — no script will run on this entity",
                     static_cast<uint32_t>(entity),
                     static_cast<unsigned long long>(sc->scriptAssetId.hi),
                     static_cast<unsigned long long>(sc->scriptAssetId.lo),
                     sc->moduleName.c_str());
        return ScriptEngine::kInvalidInstance;
    }
    if (asset->sourceCode.empty())
    {
        HE_LOG_WARN(Script, "Entity %u: script '%s' is empty — nothing to run",
                    static_cast<uint32_t>(entity), asset->name.c_str());
        return ScriptEngine::kInvalidInstance;
    }
    if (!isScriptLoaded(sc->moduleName, asset->language))
    {
        if (!loadScript(sc->moduleName, asset->sourceCode, asset->language))
            return ScriptEngine::kInvalidInstance;   // loadScript already logged why
    }
    const auto instId = createInstance(sc->moduleName, entity, asset->language);
    if (instId == ScriptEngine::kInvalidInstance) return ScriptEngine::kInvalidInstance;
    injectProperties(instId, sc->properties);
    callOnStart(instId);
    return instId;
}

int ScriptContext::startWorldScripts(ContentManager& cm, InstanceMap& out)
{
    if (!m_world) return 0;
    int started = 0, attempted = 0;
    // Switched off (its own Active box or an ancestor's) means the script does
    // not start — not "starts and fails", so it is not counted as attempted.
    const HE::ActiveFilter active(m_world->registry());
    for (auto [entity, sc] : m_world->registry().view<ScriptComponent>().each())
    {
        // HorizonCode classes share this component but belong to EntityHost —
        // counting them here would report every one of them as a script that
        // "failed to start".
        if (cm.assetType(sc.scriptAssetId) == HE::AssetType::HorizonCodeClass) continue;
        if (active.off(entity)) continue;
        ++attempted;
        const auto instId = startEntityScript(entity, cm);
        if (instId == ScriptEngine::kInvalidInstance) continue;
        out[static_cast<uint32_t>(entity)] = instId;
        ++started;
    }
    if (started != attempted)
        HE_LOG_WARN(Script, "Started %d of %d entity script(s) — %d failed to start",
                    started, attempted, attempted - started);
    else if (started > 0)
        HE_LOG_INFO(Script, "Started %d entity script(s)", started);
    return started;
}

int ScriptContext::startScriptsFor(const std::vector<entt::entity>& entities,
                                   ContentManager& cm, InstanceMap& out)
{
    if (!m_world) return 0;
    int started = 0;
    const HE::ActiveFilter active(m_world->registry());
    for (entt::entity entity : entities)
    {
        if (active.off(entity)) continue;   // switched off: not started, like at play start
        const auto instId = startEntityScript(entity, cm);
        if (instId == ScriptEngine::kInvalidInstance) continue;
        out[static_cast<uint32_t>(entity)] = instId;
        ++started;
    }
    return started;
}

// Shared reporting for the per-callback entry points. A runtime error in a
// script callback is a genuine bug the developer must see, but onUpdate runs
// every frame for every instance — so the report is throttled instead of being
// dropped or spamming 60 lines a second.
//
// Throttled per INSTANCE and callback, not per callback alone. This used to be
// one HE_LOG_THROTTLE per entry point, whose cooldown is a single static per
// expansion site: with two instances both failing in onUpdate, the one the host
// ticked first took the one slot of every 2 s window, and the second was not
// delayed but never reported at all — its error looked exactly like a script
// that does nothing. A first report always goes out; only the repeats of the
// SAME instance in the SAME callback wait.
const char* ScriptContext::internCallbackName(const std::string& fn)
{
    // A handler name an event or a remote call names (onInputPressed, an RPC's
    // own): kept for the life of the context, one entry per distinct name.
    return m_callbackNames.insert(fn).first->c_str();
}

void ScriptContext::reportCallbackError(InstanceId id, const char* cbName, IScriptBackend* b)
{
	constexpr int64_t kCooldownMs = 2000;
	const int64_t now = HE::Log::detail::monotonicMillis();
	int64_t& next = m_callbackReportNext[CallbackKey{ id, cbName }];
	if (now < next) return;
	next = now + kCooldownMs;
	HE_LOG_ERROR(Script, "%s script instance %llu failed in %s(): %s",
	             langName(langOf(id)), static_cast<unsigned long long>(rawId(id)),
	             cbName, b->lastError().c_str());
}

// The calling instance (callingInstance()): set around every callback this
// context runs, restored after it, so a callback that triggers another
// instance's (an event it fires) gets its own back.
namespace {
thread_local ScriptEngine::InstanceId t_callingInstance = 0;
struct CallingScope
{
    ScriptEngine::InstanceId prev;
    explicit CallingScope(ScriptEngine::InstanceId id) : prev(t_callingInstance) { t_callingInstance = id; }
    ~CallingScope() { t_callingInstance = prev; }
};
} // namespace

ScriptEngine::InstanceId ScriptContext::callingInstance() { return t_callingInstance; }

#define HE_SCRIPT_CALL(cbName, expr)                                            \
	do {                                                                        \
		if (expr) return true;                                                  \
		reportCallbackError(id, cbName, b);                                     \
		return false;                                                           \
	} while (0)

bool ScriptContext::callOnStart(ScriptEngine::InstanceId id)
{
    IScriptBackend* b = backendForId(id); m_lastBackend = b; CallingScope calling(id);
    HE_SCRIPT_CALL("onBeginPlay", b->callOnStart(rawId(id)));
}

bool ScriptContext::callOnUpdate(ScriptEngine::InstanceId id, float dt)
{
    IScriptBackend* b = backendForId(id); m_lastBackend = b; CallingScope calling(id);
    HE_SCRIPT_CALL("onTick", b->callOnUpdate(rawId(id), dt));
}

bool ScriptContext::callOnAnimationNotify(ScriptEngine::InstanceId id, const std::string& name)
{
    IScriptBackend* b = backendForId(id); m_lastBackend = b; CallingScope calling(id);
    HE_SCRIPT_CALL("onAnimationNotify", b->callOnAnimationNotify(rawId(id), name));
}

bool ScriptContext::callOnAnimationNotifyBegin(ScriptEngine::InstanceId id, const std::string& name)
{
    IScriptBackend* b = backendForId(id); m_lastBackend = b; CallingScope calling(id);
    HE_SCRIPT_CALL("onAnimationNotifyBegin", b->callOnAnimationNotifyBegin(rawId(id), name));
}

bool ScriptContext::callOnAnimationNotifyEnd(ScriptEngine::InstanceId id, const std::string& name)
{
    IScriptBackend* b = backendForId(id); m_lastBackend = b; CallingScope calling(id);
    HE_SCRIPT_CALL("onAnimationNotifyEnd", b->callOnAnimationNotifyEnd(rawId(id), name));
}

bool ScriptContext::callOnUIEvent(ScriptEngine::InstanceId id, UIScriptEvent ev)
{
    IScriptBackend* b = backendForId(id); m_lastBackend = b; CallingScope calling(id);
    HE_SCRIPT_CALL("onUIEvent", b->callOnUIEvent(rawId(id), ev));
}

bool ScriptContext::callOnRep(ScriptEngine::InstanceId id, const std::string& varName,
                              const HorizonCode::Value& oldValue)
{
    IScriptBackend* b = backendForId(id); m_lastBackend = b; CallingScope calling(id);
    if (langOf(id) == HE::ScriptLanguage::Python)
        HE_SCRIPT_CALL("onRep", b->callOnRep(rawId(id), varName, oldValue));

    // Lua: the VALUE is pushed here, with luaPushFieldValue — the same shape a
    // struct, a map (with its `__keys` sidecar) or an enum takes anywhere else
    // across this boundary, and the shape luaToStructValue reads back. The
    // engine only supplies the call (ScriptEngine::callInstanceMethod).
    //
    // The name is used verbatim after the prefix: `health` gives onRep_health,
    // and a variable somebody declared as `Health` gives onRep_Health. Folding
    // the case would make two different declarations collide on one handler.
    const std::string fn = "onRep_" + varName;
    HE_SCRIPT_CALL("onRep", m_engine.callInstanceMethod(
        rawId(id), fn.c_str(),
        [&oldValue](lua_State* L) { luaPushFieldValue(L, oldValue, 0); return 1; }));
}

bool ScriptContext::callOnChanged(ScriptEngine::InstanceId id, const std::string& varName,
                                  uint32_t source, const HorizonCode::Value& oldValue,
                                  const HorizonCode::Value& newValue)
{
    IScriptBackend* b = backendForId(id); m_lastBackend = b; CallingScope calling(id);
    if (langOf(id) == HE::ScriptLanguage::Python)
        HE_SCRIPT_CALL("onChanged", b->callOnChanged(rawId(id), varName, source, oldValue, newValue));

    // Lua: pushed here with luaPushFieldValue, exactly as callOnRep does it,
    // and the name verbatim after the prefix for the same reason.
    const std::string fn = "onChanged_" + varName;
    HE_SCRIPT_CALL("onChanged", m_engine.callInstanceMethod(
        rawId(id), fn.c_str(),
        [&](lua_State* L) {
            // The source is an entity: an Engine.Entity like every event's entity.
            HorizonCode::Value src = HorizonCode::Value::ofInt(static_cast<int>(source));
            src.typeName = "handle:Entity";
            luaPushFieldValue(L, src, 0);
            luaPushFieldValue(L, oldValue, 0);
            luaPushFieldValue(L, newValue, 0);
            return 3;
        }));
}

bool ScriptContext::callRpc(ScriptEngine::InstanceId id, const std::string& fn,
                            const std::vector<HorizonCode::Value>& args)
{
    IScriptBackend* b = backendForId(id); m_lastBackend = b; CallingScope calling(id);
    if (!b) return false;
    // Every event that reaches a script this way (input, contacts, water, a
    // widget's, an RPC) fails loudly here, in one place: a raise inside the
    // handler is logged like one in onUpdate, never swallowed.
    bool raised = false;
    if (langOf(id) == HE::ScriptLanguage::Python)
    {
        if (!b->callRpc(rawId(id), fn, args)) return false;
        raised = !b->lastError().empty();
    }
    else
    {
        // Lua: the ARGUMENTS are pushed here, with luaPushFieldValue — the same
        // shape a struct, a map (with its `__keys` sidecar) or an enum takes
        // anywhere else across this boundary, exactly as callOnRep does it. The
        // engine only supplies the call.
        if (!m_engine.hasInstanceMethod(rawId(id), fn.c_str())) return false;
        raised = !m_engine.callInstanceMethod(rawId(id), fn.c_str(), [&args](lua_State* L) {
            int pushed = 0;
            for (const HorizonCode::Value& v : args)
            {
                // An event's vector argument is an Engine.Vec3 / Engine.Vec2 (its
                // [1] [2] [3] still read, Engine.Vec3's __index); inside a list or
                // a struct (a Contact) a vector keeps the table form.
                const bool vec = !v.isArray && (v.type == HorizonCode::PinType::Vec3 ||
                                                v.type == HorizonCode::PinType::Vec2);
                if (vec) luaPushEngineVector(L, v, v.type);
                else     luaPushFieldValue(L, v, 0);
                ++pushed;
            }
            return pushed;
        });
    }
    // The handler's name as a stable pointer (the cooldown keys on it).
    if (raised) reportCallbackError(id, internCallbackName(fn), b);
    // TRUE even when the call itself raised: the instance HAD the method, so
    // the call was claimed. Handing it on to the next frontend after an error
    // would run the same intent twice.
    return true;
}

bool ScriptContext::callOnNetEvent(ScriptEngine::InstanceId id, NetScriptEvent ev, int arg)
{
    IScriptBackend* b = backendForId(id); m_lastBackend = b; CallingScope calling(id);
    HE_SCRIPT_CALL("onNetEvent", b->callOnNetEvent(rawId(id), ev, arg));
}

#undef HE_SCRIPT_CALL

bool ScriptContext::hotReloadScript(const std::string& name, const std::string& source)
{
    IScriptBackend* b = backendForName(name); m_lastBackend = b;
    const bool ok = b->hotReloadScript(name, source);
    if (ok) HE_LOG_INFO(Script, "Hot-reloaded script '%s'", name.c_str());
    else    HE_LOG_ERROR(Script, "Hot reload of '%s' failed (previous version stays live): %s",
                         name.c_str(), b->lastError().c_str());
    return ok;
}

bool ScriptContext::hotReloadScript(const std::string& name, const std::string& source,
                                    HE::ScriptLanguage lang)
{
    IScriptBackend* b = (lang == HE::ScriptLanguage::Python)
                            ? static_cast<IScriptBackend*>(m_py.get())
                            : &m_engine;
    if (!b)
    {
        m_lastBackend = &m_engine;
        HE_LOG_ERROR(Python, "Hot reload of '%s' skipped: this build has no Python backend",
                     name.c_str());
        return false;
    }
    m_lastBackend = b;
    const bool ok = b->hotReloadScript(name, source);
    if (ok) HE_LOG(Script, Info, "Hot-reloaded %s script '%s'", langName(lang), name.c_str());
    else    HE_LOG(Script, Error, "Hot reload of %s script '%s' failed "
                                  "(previous version stays live): %s",
                   langName(lang), name.c_str(), b->lastError().c_str());
    return ok;
}

bool ScriptContext::isScriptLoaded(const std::string& name) const
{
    if (m_engine.isScriptLoaded(name)) return true;
    return m_py && m_py->isScriptLoaded(name);
}

bool ScriptContext::isScriptLoaded(const std::string& name, HE::ScriptLanguage lang) const
{
    if (lang == HE::ScriptLanguage::Python) return m_py && m_py->isScriptLoaded(name);
    return m_engine.isScriptLoaded(name);
}

size_t ScriptContext::loadedScriptCount() const
{
    return m_engine.loadedScriptCount() + (m_py ? m_py->loadedScriptCount() : 0);
}

size_t ScriptContext::instanceCount() const
{
    return m_engine.instanceCount() + (m_py ? m_py->instanceCount() : 0);
}

const std::string& ScriptContext::lastError() const
{
    return m_lastBackend->lastError();
}

void ScriptContext::injectProperties(ScriptEngine::InstanceId id,
                                     const std::unordered_map<std::string, ScriptPropValue>& props)
{
    backendForId(id)->injectProperties(rawId(id), props);
}
