#pragma once
// Engine::Storage::SaveGame (docs/engine-api-inventory/Storage.md "SaveGame"):
// game progress. Exactly one save document is active at a time; its fields are
// the project's SaveGameTemplate asset (typed, with defaults), and the entities
// with a SaveStateComponent store their state in it. create()/load() and every
// field work in memory; write() puts it on disk (Saves/<id>.json, atomically).
// Ids are A-Z a-z 0-9 _ -. Every failure logs and answers false / the fallback.
//
// The static functions act on the active document; create()/load() also hand out
// a Save handle for it (`auto save = SaveGame::load("main"); save.number("score")`),
// which goes invalid when another document becomes active or it is closed.
#include <Engine/EngineTypes.h>
#include <Engine/World/Entity.h>
#include <cstdint>
#include <string>
#include <vector>

namespace Engine {

// The active save document, as SaveGame::create()/load() return it. isValid() =
// it is still the active one (false also when create/load failed).
class Save
{
public:
    constexpr Save() = default;
    constexpr Save(uint32_t id) : m_id(id) {}
    constexpr uint32_t id() const { return m_id; }
    constexpr operator uint32_t() const { return m_id; }

    bool        isValid() const;
    float       number(const std::string& field, float fallback = 0.0f) const;
    bool        setNumber(const std::string& field, float value) const;
    std::string string(const std::string& field, const std::string& fallback = "") const;
    bool        setString(const std::string& field, const std::string& value) const;
    bool        write() const;
    void        close() const;

private:
    uint32_t m_id = 0;
};

namespace Storage::SaveGame {

// A new document from the project's default template, replacing the active one
// (unwritten). Nothing is on disk until write().
::Engine::Save create(const std::string& id);
::Engine::Save load(const std::string& id);
bool write();
// Drops the active document, unwritten changes included.
void close();
// "" when none is active.
std::string activeId();
// The saves on disk, sorted.
std::vector<std::string> list();
bool exists(const std::string& id);
// Deletes the file; the active document stays.
bool remove(const std::string& id);
// The template's field names, in its order.
std::vector<std::string> fields();

// Float and Int fields (an Int field truncates), and Enum fields by number.
bool        setNumber(const std::string& field, float value);
float       number(const std::string& field, float fallback = 0.0f);
bool        setString(const std::string& field, const std::string& value);
std::string string(const std::string& field, const std::string& fallback = "");
bool        setBool(const std::string& field, bool value);
bool        boolean(const std::string& field, bool fallback = false);
bool        setVec3(const std::string& field, Vec3 value);
Vec3        vec3(const std::string& field, Vec3 fallback = Vec3(0.0f));
// An Enum field by its entry's value. The templates take the enum itself.
bool        setEnum(const std::string& field, int value);
int         enumValue(const std::string& field, int fallback = 0);
template <class E> bool setEnum(const std::string& field, E value)
{ return setEnum(field, static_cast<int>(value)); }
template <class E> E enumValue(const std::string& field, E fallback)
{ return static_cast<E>(enumValue(field, static_cast<int>(fallback))); }
// A Struct field (and the Vec2, Color, Transform, list, set and map shapes it
// holds) as the save file's JSON object; "__type" names the struct.
bool        setStruct(const std::string& field, const std::string& json);
std::string structValue(const std::string& field);

// The entity's SaveStateComponent state in the active document (play mode only):
// entity.saveState() / applySavedState() / hasSavedState().
bool saveEntityState(const ::Engine::Entity& entity);
bool applyEntityState(const ::Engine::Entity& entity);
bool hasEntityState(const ::Engine::Entity& entity);

namespace Save {
bool        isValid(::Engine::Save save);
float       number(::Engine::Save save, const std::string& field, float fallback = 0.0f);
bool        setNumber(::Engine::Save save, const std::string& field, float value);
std::string string(::Engine::Save save, const std::string& field, const std::string& fallback = "");
bool        setString(::Engine::Save save, const std::string& field, const std::string& value);
bool        write(::Engine::Save save);
void        close(::Engine::Save save);
} // namespace Save

} // namespace Storage::SaveGame

} // namespace Engine
