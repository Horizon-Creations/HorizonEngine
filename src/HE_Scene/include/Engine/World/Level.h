#pragma once
// Engine::World::Level: loading levels and additive zones (World.md; "Level" is
// the one name, owner decision 2026-12-01). Every load and zone change is a
// request the app carries out at the end of the frame, in the order made; a
// getter right after a setter still sees the old state.
#include <Engine/EngineTypes.h>
#include <Engine/Content/Asset.h>

namespace Engine {

// A level loaded additively into the current one. Valid while the app knows the
// zone: from the end of the frame that loads it until it is unloaded (ids are
// never reused, so a stale handle stays invalid). Right after loadAdditive the
// zone is not loaded yet: isValid() is false, setVisible/setPosition still queue.
class Zone
{
public:
    constexpr Zone() = default;
    constexpr Zone(uint32_t id) : m_id(id) {}
    constexpr uint32_t id() const { return m_id; }
    constexpr operator uint32_t() const { return m_id; }

    bool isValid() const;
    void unload() const;
    void setVisible(bool visible) const;
    Vec3 position() const;
    void setPosition(Vec3 position) const;
    Content::LevelAsset level() const;

private:
    uint32_t m_id = 0;
};

namespace World::Level {

// Replace the current level with `level` (at the next frame boundary). With
// `hidden`, it loads in the background and activatePending() swaps it in.
void load(const Content::LevelAsset& level, bool hidden = false);
// `level` beside the current one, its root at `position`.
::Engine::Zone loadAdditive(const Content::LevelAsset& level, bool hidden = false,
                            Vec3 position = Vec3(0.0f));
// Present the level a hidden load() prepared.
void activatePending();
bool hasPendingLevel();
std::vector<::Engine::Zone> loadedZones();
// The project's levels (the packed index in a shipped game).
std::vector<Content::LevelAsset> available();

// The Zone handle's functions (zone.unload() …).
namespace Zone {
bool isValid(::Engine::Zone zone);
void unload(::Engine::Zone zone);
void setVisible(::Engine::Zone zone, bool visible);
// The zone root's local position.
Vec3 position(::Engine::Zone zone);
// Moves the whole zone; its bodies are rebuilt (dynamic velocity is dropped).
void setPosition(::Engine::Zone zone, Vec3 position);
// The level it was loaded from; empty for an unknown zone.
Content::LevelAsset level(::Engine::Zone zone);
} // namespace Zone

} // namespace World::Level

inline bool Zone::isValid() const                  { return World::Level::Zone::isValid(*this); }
inline void Zone::unload() const                   { World::Level::Zone::unload(*this); }
inline void Zone::setVisible(bool v) const         { World::Level::Zone::setVisible(*this, v); }
inline Vec3 Zone::position() const                 { return World::Level::Zone::position(*this); }
inline void Zone::setPosition(Vec3 p) const        { World::Level::Zone::setPosition(*this, p); }
inline Content::LevelAsset Zone::level() const     { return World::Level::Zone::level(*this); }

} // namespace Engine
