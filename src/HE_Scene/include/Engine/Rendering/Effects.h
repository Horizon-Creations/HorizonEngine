#pragma once
// Engine::Rendering::Effects: particle effects (docs/engine-api-inventory/Rendering.md).
// An entity's emitter is a handle, entity.particleEmitter(), with its own
// play/stop/burst — so a trail's play can never be mistaken for it.
#include <Engine/EngineTypes.h>
#include <cstdint>

namespace Engine {

class Entity;

// The particle emitter on an entity. A handle: its id is the entity's, and every
// function is silent (false, 0) while the entity has no emitter.
class ParticleEmitter
{
public:
    constexpr ParticleEmitter() = default;
    constexpr ParticleEmitter(uint32_t entityId) : m_id(entityId) {}
    constexpr uint32_t id() const { return m_id; }
    constexpr operator uint32_t() const { return m_id; }

    void play() const;
    void stop() const;
    int  burst(int count) const;
    bool isPlaying() const;

private:
    uint32_t m_id = 0;
};

namespace Rendering::Effects {

// The emitter on `entity` (entity.particleEmitter()).
::Engine::ParticleEmitter particleEmitter(::Engine::Entity entity);

namespace ParticleEmitter {
// Restart from the beginning (a one-shot that ran needs this to run again);
// particles already out are kept.
void play(::Engine::ParticleEmitter emitter);
// Soft stop: nothing new is emitted, live particles finish their lifetime.
void stop(::Engine::ParticleEmitter emitter);
// `count` particles at once, ignoring the rate; answers how many were made (the
// emitter's maxParticles caps it, count <= 0 makes none). A burst un-stops.
int  burst(::Engine::ParticleEmitter emitter, int count);
// Still emitting, or particles still alive.
bool isPlaying(::Engine::ParticleEmitter emitter);
} // namespace ParticleEmitter

} // namespace Rendering::Effects

inline void ParticleEmitter::play() const { Rendering::Effects::ParticleEmitter::play(*this); }
inline void ParticleEmitter::stop() const { Rendering::Effects::ParticleEmitter::stop(*this); }
inline int  ParticleEmitter::burst(int count) const { return Rendering::Effects::ParticleEmitter::burst(*this, count); }
inline bool ParticleEmitter::isPlaying() const { return Rendering::Effects::ParticleEmitter::isPlaying(*this); }

} // namespace Engine
