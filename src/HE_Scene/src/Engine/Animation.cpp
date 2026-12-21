// Engine::Animation::{Animator, Sequence} (Thema 360, Animation.md). Each forwards
// to the HE::impl function that does the work, in the caller's context.
#include <Engine/Animation/Animator.h>
#include <Engine/Animation/Sequence.h>
#include <Engine/World/Entity.h>
#include "EngineImpl.h"

namespace Engine::Animation {

namespace an = HE::impl::animator;
namespace sq = HE::impl::sequence;

namespace Animator {
void setParam(const ::Engine::Entity& e, const std::string& n, float v) { an::setParam(detail::ctx(), e.id(), n, v); }
void setBool(const ::Engine::Entity& e, const std::string& n, bool v)   { an::setBool(detail::ctx(), e.id(), n, v); }
void setInt(const ::Engine::Entity& e, const std::string& n, int v)     { an::setInt(detail::ctx(), e.id(), n, v); }
void setTrigger(const ::Engine::Entity& e, const std::string& n)        { an::setTrigger(detail::ctx(), e.id(), n); }
float param(const ::Engine::Entity& e, const std::string& n)            { return an::getParam(detail::ctx(), e.id(), n); }
std::string state(const ::Engine::Entity& e)                            { return an::getState(detail::ctx(), e.id()); }
std::vector<std::string> notifiesOf(const Content::AnimationClipAsset& clip)
{ return an::notifiesOf(detail::ctx(), clip.path()); }
void setLayerWeight(const ::Engine::Entity& e, const std::string& l, float w)
{ an::setLayerWeight(detail::ctx(), e.id(), l, w); }
float layerWeight(const ::Engine::Entity& e, const std::string& l)      { return an::getLayerWeight(detail::ctx(), e.id(), l); }
void playLayer(const ::Engine::Entity& e, const std::string& l)         { an::playLayer(detail::ctx(), e.id(), l); }
std::vector<std::string> layerNames(const ::Engine::Entity& e)          { return an::layerNames(detail::ctx(), e.id()); }
} // namespace Animator

EntityAnimator::EntityAnimator(const ::Engine::Entity& e) : m_entity(e.id()) {}
void EntityAnimator::setParam(const std::string& n, float v) const       { Animator::setParam(m_entity, n, v); }
void EntityAnimator::setBool(const std::string& n, bool v) const         { Animator::setBool(m_entity, n, v); }
void EntityAnimator::setInt(const std::string& n, int v) const           { Animator::setInt(m_entity, n, v); }
void EntityAnimator::setTrigger(const std::string& n) const              { Animator::setTrigger(m_entity, n); }
float EntityAnimator::param(const std::string& n) const                  { return Animator::param(m_entity, n); }
std::string EntityAnimator::state() const                                { return Animator::state(m_entity); }
void EntityAnimator::setLayerWeight(const std::string& l, float w) const { Animator::setLayerWeight(m_entity, l, w); }
float EntityAnimator::layerWeight(const std::string& l) const            { return Animator::layerWeight(m_entity, l); }
void EntityAnimator::playLayer(const std::string& l) const               { Animator::playLayer(m_entity, l); }
std::vector<std::string> EntityAnimator::layerNames() const              { return Animator::layerNames(m_entity); }

namespace Sequence {
bool play(const ::Engine::Entity& e)                 { return sq::play(detail::ctx(), e.id()); }
void pause(const ::Engine::Entity& e)                { sq::pause(detail::ctx(), e.id()); }
void stop(const ::Engine::Entity& e)                 { sq::stop(detail::ctx(), e.id()); }
void setTime(const ::Engine::Entity& e, float s)     { sq::setTime(detail::ctx(), e.id(), s); }
float time(const ::Engine::Entity& e)                { return sq::getTime(detail::ctx(), e.id()); }
float duration(const ::Engine::Entity& e)            { return sq::duration(detail::ctx(), e.id()); }
bool isPlaying(const ::Engine::Entity& e)            { return sq::isPlaying(detail::ctx(), e.id()); }
void bindSlot(const ::Engine::Entity& e, const std::string& binding, const ::Engine::Entity& target)
{ sq::bindSlot(detail::ctx(), e.id(), binding, target.id()); }
} // namespace Sequence

EntitySequence::EntitySequence(const ::Engine::Entity& e) : m_entity(e.id()) {}
bool EntitySequence::play() const                    { return Sequence::play(m_entity); }
void EntitySequence::pause() const                   { Sequence::pause(m_entity); }
void EntitySequence::stop() const                    { Sequence::stop(m_entity); }
void EntitySequence::setTime(float s) const          { Sequence::setTime(m_entity, s); }
float EntitySequence::time() const                   { return Sequence::time(m_entity); }
float EntitySequence::duration() const               { return Sequence::duration(m_entity); }
bool EntitySequence::isPlaying() const               { return Sequence::isPlaying(m_entity); }
void EntitySequence::bindSlot(const std::string& b, const ::Engine::Entity& t) const { Sequence::bindSlot(m_entity, b, t); }

} // namespace Engine::Animation
