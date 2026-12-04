#pragma once
// Engine::World::Water: lakes, ponds and the water brush on a landscape, and
// what the water does to the things in it (World.md "Water"). Horizontal
// positions are Vec2 (x = world X, y = world Z); levels and heights are WORLD Y.
// The landscape calls take the Terrain entity, the lake calls the lake's spline
// entity; the physics calls (surfaceAt … disturb) take neither. Entering and
// leaving the water are the events onEnterWater / onLeaveWater
// (Scripting::Object), not a call.
#include <Engine/EngineTypes.h>
#include <cstdint>

namespace Engine {

class Entity;

// One body of water on a landscape (a lake or a painted pond). Invalid = none,
// which is also how "dry" reads.
class WaterBody
{
public:
    constexpr WaterBody() = default;
    constexpr WaterBody(uint32_t id) : m_id(id) {}
    constexpr uint32_t id() const { return m_id; }
    constexpr operator uint32_t() const { return m_id; }

    bool isValid() const;
    // World::Water's body calls with the body in hand (World.md "Handles"):
    // body.wetCellCount(terrain), body.spline(terrain) (lakeSpline).
    int wetCellCount(const Entity& terrain) const;
    Entity spline(const Entity& terrain) const;

private:
    uint32_t m_id = 0;
};

namespace World::Water {

// The painted level at a place: `level` is 0 when it is dry, read isWet first.
struct WaterLevel
{
    bool  isWet = false;
    float level = 0.0f;
};
// The live surface (waves included): `height` is 0 when it is dry.
struct WaterSurface
{
    bool  isWet  = false;
    float height = 0.0f;
};

// A lake inside the closed spline (>= 3 points) at world height `level`; `dig`
// lowers the ground under it by `depth` with banks `bank` wide. Invalid when the
// terrain is no landscape, the spline is not closed, already a lake or off it.
::Engine::WaterBody createLake(const ::Engine::Entity& terrain, const ::Engine::Entity& spline,
                               float level, bool dig, float depth, float bank);
// The same with the level `above` the lowest ground under the outline.
::Engine::WaterBody createLakeAtGround(const ::Engine::Entity& terrain, const ::Engine::Entity& spline,
                                       float above, bool dig, float depth, float bank);
// Re-fits the lake to its spline: the changed cell count, -1 if it is no lake.
int reshapeLake(const ::Engine::Entity& spline);
// Lowers the ground under the lake: the lowered point count, -1 if it is no lake.
int digLake(const ::Engine::Entity& spline, float depth, float bank);
bool setLakeLevel(const ::Engine::Entity& spline, float level);
// The spline and the dug ground stay.
bool removeLake(const ::Engine::Entity& spline);
// A painted pond becomes a lake with a new spline (returned; invalid on failure).
::Engine::Entity convertToLake(const ::Engine::Entity& terrain, ::Engine::WaterBody body);
// One full-strength dab of the water brush; the changed cell count.
int paint(const ::Engine::Entity& terrain, Vec2 position, float radius, float falloff);
// Takes the water of every body under the dab away (a lake keeps body and spline).
int erase(const ::Engine::Entity& terrain, Vec2 position, float radius, float falloff);
::Engine::WaterBody bodyAt(const ::Engine::Entity& terrain, Vec2 position);
WaterLevel levelAt(const ::Engine::Entity& terrain, Vec2 position);
::Engine::WaterBody lakeBody(const ::Engine::Entity& spline);
// The lake's spline; invalid for a painted pond.
::Engine::Entity lakeSpline(const ::Engine::Entity& terrain, ::Engine::WaterBody body);
// Wet cells of the body; an invalid body counts all the landscape's water.
int wetCellCount(const ::Engine::Entity& terrain, ::Engine::WaterBody body);

// The highest surface at the place, waves included (the physics clock while
// playing, t = 0 otherwise).
WaterSurface surfaceAt(Vec2 position);
// Metres of water over the ground, waves included; 0 when it is dry.
float depthAt(Vec2 position);
// The current in m/s, world axes; zero where it is dry.
Vec3 flowAt(Vec2 position);
// 0..1 of the entity's body under water as of the last physics step.
float submergedShare(const ::Engine::Entity& entity);
// Lift / weight (1 floats); 0 out of the water or without physics.
float buoyancy(const ::Engine::Entity& entity);
// A ring on the water (radius 0.05..6 m, strength 0..1) that drifts with the
// current. Display only; needs a running physics world.
void disturb(Vec2 position, float radius, float strength);
// The body's current, world m/s on x and z (held to ±50).
bool setFlow(const ::Engine::Entity& terrain, ::Engine::WaterBody body, Vec2 flow);

namespace WaterBody {
// Whether the handle names a body (1..65535); whether it still exists is the
// landscape's to say (wetCellCount, lakeSpline).
bool isValid(::Engine::WaterBody body);
} // namespace WaterBody

} // namespace World::Water

namespace World {

// The member form of World::Water on the terrain or spline entity:
// terrain.water().paint(p, 4, 0), spline.water().setLakeLevel(31).
class EntityWater
{
public:
    explicit EntityWater(const ::Engine::Entity& e);
    ::Engine::WaterBody createLake(const ::Engine::Entity& spline, float level, bool dig, float depth,
                                   float bank) const;
    ::Engine::WaterBody createLakeAtGround(const ::Engine::Entity& spline, float above, bool dig,
                                           float depth, float bank) const;
    int reshapeLake() const;
    int digLake(float depth, float bank) const;
    bool setLakeLevel(float level) const;
    bool removeLake() const;
    ::Engine::Entity convertToLake(::Engine::WaterBody body) const;
    int paint(Vec2 position, float radius, float falloff) const;
    int erase(Vec2 position, float radius, float falloff) const;
    ::Engine::WaterBody bodyAt(Vec2 position) const;
    Water::WaterLevel levelAt(Vec2 position) const;
    ::Engine::WaterBody lakeBody() const;
    ::Engine::Entity lakeSpline(::Engine::WaterBody body) const;
    int wetCellCount(::Engine::WaterBody body) const;
    float submergedShare() const;
    float buoyancy() const;
    bool setFlow(::Engine::WaterBody body, Vec2 flow) const;

private:
    uint32_t m_entity;
};

// The lake calls on the lake's spline entity, named for what they do to the
// lake (World.md "Handles"): spline.lake().setLevel(31), .reshape(), .dig(d, b),
// .remove(), .body(). The same functions as water().setLakeLevel and friends.
class EntityLake
{
public:
    explicit EntityLake(const ::Engine::Entity& e);
    bool setLevel(float level) const;
    int reshape() const;
    int dig(float depth, float bank) const;
    bool remove() const;
    ::Engine::WaterBody body() const;

private:
    uint32_t m_entity;
};

} // namespace World

inline bool WaterBody::isValid() const { return World::Water::WaterBody::isValid(*this); }

} // namespace Engine
