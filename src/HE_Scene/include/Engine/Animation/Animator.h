#pragma once
// Engine::Animation::Animator: steering an entity's animation state machine and
// its layers (Animation.md "Animator"). Parameters, states and layers are named
// by their authors, so they stay strings. An unknown entity, layer or parameter
// is a silent neutral answer: setters do nothing, getters give 0 / "".
// The clip notifies arrive as onAnimationNotify / onAnimationNotifyBegin /
// onAnimationNotifyEnd (World::EntityObject).
#include <Engine/EngineTypes.h>
#include <Engine/Content/Asset.h>
#include <cstdint>
#include <string>
#include <vector>

namespace Engine { class Entity; }

namespace Engine::Content { using AnimationClipAsset = Asset<AssetKind::AnimationClip>; }

namespace Engine::Animation::Animator {

// Parameters are floats (a bool or trigger is 0/1). An undeclared name creates one.
void setParam(const ::Engine::Entity& entity, const std::string& name, float value);
void setBool(const ::Engine::Entity& entity, const std::string& name, bool value);
void setInt(const ::Engine::Entity& entity, const std::string& name, int value);
// Stays set until a transition that tests it is taken.
void setTrigger(const ::Engine::Entity& entity, const std::string& name);
float param(const ::Engine::Entity& entity, const std::string& name);
// The current state's name; "" without a state machine.
std::string state(const ::Engine::Entity& entity);
// The notify names on a clip's timeline, in authoring order (loads the clip).
std::vector<std::string> notifiesOf(const Content::AnimationClipAsset& clip);
// Clamped to 0..1; the first layer of that name wins.
void setLayerWeight(const ::Engine::Entity& entity, const std::string& layer, float weight);
float layerWeight(const ::Engine::Entity& entity, const std::string& layer);
// Restarts the layer's playhead at 0 (its notifies fire again); the weight stays.
void playLayer(const ::Engine::Entity& entity, const std::string& layer);
// In stacking order.
std::vector<std::string> layerNames(const ::Engine::Entity& entity);

} // namespace Engine::Animation::Animator

namespace Engine::Animation {

// The member form on the entity: entity.animator().setParam("Speed", 3).
class EntityAnimator
{
public:
    explicit EntityAnimator(const ::Engine::Entity& e);
    void setParam(const std::string& name, float value) const;
    void setBool(const std::string& name, bool value) const;
    void setInt(const std::string& name, int value) const;
    void setTrigger(const std::string& name) const;
    float param(const std::string& name) const;
    std::string state() const;
    void setLayerWeight(const std::string& layer, float weight) const;
    float layerWeight(const std::string& layer) const;
    void playLayer(const std::string& layer) const;
    std::vector<std::string> layerNames() const;

private:
    uint32_t m_entity;
};

} // namespace Engine::Animation
