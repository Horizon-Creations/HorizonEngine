#pragma once
// Engine::Animation::Sequence: the transport of a Sequence Player (Animation.md
// "Sequence"). The entity is the cutscene's owner. The end arrives as the notify
// "SequenceFinished" (onAnimationNotify) on the owner, after the natural end and
// after a stop of a running player. Without a player the actions do nothing and
// the reads answer 0 / false.
#include <Engine/EngineTypes.h>
#include <cstdint>
#include <string>

namespace Engine { class Entity; }

namespace Engine::Animation::Sequence {

// Starts (or resumes); false without a player or on a switched-off owner.
bool play(const ::Engine::Entity& entity);
// Holds the clock and the sounds; actors, camera and input lock stay.
void pause(const ::Engine::Entity& entity);
// Rewinds to 0, stops the sounds, gives the camera and input back.
void stop(const ::Engine::Entity& entity);
// A jump: nothing in between fires. Clamped (wrapped when looping).
void setTime(const ::Engine::Entity& entity, float seconds);
float time(const ::Engine::Entity& entity);
// Seconds; 0 while loading.
float duration(const ::Engine::Entity& entity);
// False when stopped, finished or paused.
bool isPlaying(const ::Engine::Entity& entity);
// The actor slot `binding` (its name) plays `target`; an invalid target restores
// the authored actor. Works before the sequence has loaded.
void bindSlot(const ::Engine::Entity& entity, const std::string& binding, const ::Engine::Entity& target);

} // namespace Engine::Animation::Sequence

namespace Engine::Animation {

// The member form on the owner: entity.sequence().play().
class EntitySequence
{
public:
    explicit EntitySequence(const ::Engine::Entity& e);
    bool play() const;
    void pause() const;
    void stop() const;
    void setTime(float seconds) const;
    float time() const;
    float duration() const;
    bool isPlaying() const;
    void bindSlot(const std::string& binding, const ::Engine::Entity& target) const;

private:
    uint32_t m_entity;
};

} // namespace Engine::Animation
