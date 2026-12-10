#pragma once
// Engine::World::Trails: the ground pressed into snow and sand (World.md
// "Trails") — footprints, tyre lines, plowed berms. Positions are world metres
// on the ground (x = world X, y = world Z); depths and berm heights are 0..1 of
// the surface's depth; yaw is degrees about +Y (0 = +X). Without a world every
// call does nothing and every read is 0.
#include <Engine/EngineTypes.h>

namespace Engine::World::Trails {

HE_ENGINE_ENUM(TrailSurface, "World.Trails", Snow, Sand)

// An ellipse pressed in (half-extents length/2 and width/2), no heap.
void stampFootprint(Vec2 position, float length, float width, float yawDegrees, float depth,
                    TrailSurface surface);
// A pressed capsule from `from` to `to` (a tyre or sled line).
void stampCapsule(Vec2 from, Vec2 to, float radius, float depth, TrailSurface surface);
// A groove with a berm heaped beside it; call every frame with the previous and
// the current position.
void plowCapsule(Vec2 from, Vec2 to, float radius, float depth, float bermWidth, float bermHeight,
                 TrailSurface surface);
// How deep the ground is pressed here, 0..1 (0 on a berm): what footstep audio reads.
float depthAt(Vec2 position);
// The ground's offset in metres: negative in a groove, positive on a berm.
float heightOffsetAt(Vec2 position);
// Wipes every trail.
void clear();
// Into / out of the active save game (Storage::SaveGame first). Loading heals
// `elapsedSeconds` of weather in one go (capped at a day); an empty slot clears.
// False without an active save or for a damaged slot.
bool saveToSaveGame();
bool loadFromSaveGame(float elapsedSeconds);

} // namespace Engine::World::Trails
