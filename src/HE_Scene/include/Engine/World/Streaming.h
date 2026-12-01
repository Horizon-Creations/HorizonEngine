#pragma once
// Engine::World::Streaming: the cells of a streamed level (World.md). Positions
// are world positions; without a streamed level every answer is the neutral one.
#include <Engine/EngineTypes.h>

namespace Engine {

// Keeps the cells around a place loaded, as if a camera stood there (a
// teleport's destination, a cutscene). Released by unpin() or when the level ends.
class StreamingPin
{
public:
    constexpr StreamingPin() = default;
    constexpr StreamingPin(uint32_t id) : m_id(id) {}
    constexpr uint32_t id() const { return m_id; }
    constexpr operator uint32_t() const { return m_id; }

    bool isValid() const;
    bool unpin() const;

private:
    uint32_t m_id = 0;
};

namespace World::Streaming {

// One cell of the level's grid (built-in struct World.Streaming.StreamingCell).
// `exists` is false outside the level's cells and without a streamed level.
struct StreamingCell
{
    int  x = 0;
    int  z = 0;
    bool exists = false;
};

StreamingCell cellAt(Vec3 position);
// Whether the cell is fully built.
bool isLoaded(const StreamingCell& cell);
// True when nothing around `position` is still streaming (nothing to wait for).
bool isSettled(Vec3 position, float radius);
// radius <= 0 uses the level's load radius. Invalid when nothing streams.
::Engine::StreamingPin pin(Vec3 position, float radius = 0.0f);

namespace StreamingPin {
// Whether the pin is still held.
bool isValid(::Engine::StreamingPin pin);
// False for a pin that is not held (never was, or released already).
bool unpin(::Engine::StreamingPin pin);
} // namespace StreamingPin

} // namespace World::Streaming

inline bool StreamingPin::isValid() const { return World::Streaming::StreamingPin::isValid(*this); }
inline bool StreamingPin::unpin() const   { return World::Streaming::StreamingPin::unpin(*this); }

} // namespace Engine
