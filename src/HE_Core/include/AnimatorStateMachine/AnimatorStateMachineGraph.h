// The authored data behind an AnimatorStateMachine asset — states + transitions
// + default param values. Lives in HE_Core (like HE::ParticleGraph) rather than
// alongside AnimatorStateMachineComponent (HE_Scene), because ContentManager
// (HE_Core) needs a type it's allowed to hold: HE_Core cannot depend on HE_Scene.
//
// Deliberately simpler than HE::ParticleGraph/MaterialGraph: there is no
// evaluate() step. A state machine has no per-instance randomization or
// procedural inputs — the parsed graph IS what AnimationStateMachineSystem
// (HE_Scene) consumes directly, node-for-node, not a resolved-config
// indirection. This also means no GraphEditor node-graph model is needed for
// states — the editor just edits this struct's vectors directly (states get
// canvas positions via x/y, same as before this became an asset).
#pragma once

#include <Types/Defines.h> // HE_API
#include <Types/UUID.h>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace HE
{

// IsSet is the trigger condition: true while the value is not 0, and the trigger
// is cleared when a transition carrying it is TAKEN (never while evaluating).
enum class TransitionOp : uint8_t { Greater = 0, Less = 1, Equal = 2, NotEqual = 3, IsSet = 4 };

// What a parameter is authored as. Every VALUE stays in the float map (int as a
// whole number, bool and trigger as 0/1): the type matters where somebody writes
// or edits, not where conditions are evaluated — the operator says enough there.
enum class ParamType : uint8_t { Float = 0, Int = 1, Bool = 2, Trigger = 3 };

constexpr ParamType paramTypeFromInt(int v)
{
    return v >= (int)ParamType::Float && v <= (int)ParamType::Trigger
        ? static_cast<ParamType>(v) : ParamType::Float;
}

// A saved `op` is a raw int, and two JSON readers parse it: animatorStateMachineFromJson
// (the asset's own JSON) and SceneSerializer's legacy inline-component migration path
// (user .hescene JSON, pre-asset format). A file
// from a newer editor — or a hand-edit — can name an operator this build does not
// have; casting it blind produces a TransitionOp with no valid enumerator, which
// AnimationStateMachineSystem then switch()es on — an out-of-range comparison
// silently deciding a transition. Unknown ops fall back to the field's own default
// (Greater), matching what an absent key does.
// It lives HERE, next to the enum, and not file-local in the .cpp, because that is
// exactly how the second reader ended up without it: the guard was written for
// hand-edited files but only one of the two paths could see it.
constexpr TransitionOp transitionOpFromInt(int v)
{
    switch (v)
    {
        case (int)TransitionOp::Greater: return TransitionOp::Greater;
        case (int)TransitionOp::Less:    return TransitionOp::Less;
        case (int)TransitionOp::Equal:   return TransitionOp::Equal;
        case (int)TransitionOp::NotEqual: return TransitionOp::NotEqual;
        case (int)TransitionOp::IsSet:   return TransitionOp::IsSet;
        default:                         return TransitionOp::Greater;
    }
}

struct AnimationState
{
    int         id = 0; // stable, what transitions and the canvas refer to (0 = unassigned)
    std::string name;
    HE::UUID    clipId;
    // A 1D/2D blend space instead of a single clip (HE::BlendSpace). A SET
    // blendSpaceId WINS over clipId — a state has one pose source, and a graph
    // saved before blend spaces existed simply has no such key and reads exactly
    // as it always did.
    HE::UUID    blendSpaceId;
    bool        looping = true;
    float       x = 0.0f, y = 0.0f; // persisted canvas position
};

struct AnimationCondition
{
    std::string  paramName;
    TransitionOp op        = TransitionOp::Greater;
    float        threshold = 0.5f; // ignored by IsSet
};

// Which further transitions may cut into the crossfade this one is running:
// Current = those of the state being left, Next = those of the state being
// entered. Any State transitions are candidates in both.
enum class TransitionInterruption : uint8_t { None = 0, Current = 1, Next = 2 };

constexpr TransitionInterruption interruptionFromInt(int v)
{
    return v >= (int)TransitionInterruption::None && v <= (int)TransitionInterruption::Next
        ? static_cast<TransitionInterruption>(v) : TransitionInterruption::None;
}

// Order in the graph's array IS the priority: Any State transitions first, then
// the state's own, each in array order.
struct AnimationTransition
{
    // AnimationState::id of both ends, so renaming a state touches no transition.
    // An id no state has (0 = never set) leaves the transition dangling: it is
    // kept, and never taken.
    int          fromStateId = 0;
    int          toStateId   = 0;
    // ALL have to hold. An empty list never fires, unless hasExitTime is set.
    std::vector<AnimationCondition> conditions;
    float        duration = 0.2f; // crossfade length, seconds
    // Starts from every state; fromStateId is not read. A flag and not a 0 there:
    // that is what a new transition has before its source is picked.
    bool         fromAnyState = false;
    // The conditions count only once the source state has played this far, in
    // laps of it: below 1 in every lap, from 1 on once reached and from then on.
    bool         hasExitTime = false;
    float        exitTime    = 0.9f;
    TransitionInterruption interruption = TransitionInterruption::None;
};

struct HE_API AnimatorStateMachineGraph
{
    std::vector<AnimationState>            states;
    std::vector<AnimationTransition>       transitions;
    std::unordered_map<std::string, float> defaultParams;
    // Declared type per parameter; no entry = Float. defaultParams stays the
    // list of which parameters exist, so erase from both.
    std::unordered_map<std::string, ParamType> paramTypes;
    // Initial current-state name when an entity first resolves this asset.
    // Empty → the first entry in `states` (if any).
    std::string startState;
};

// The state with this id, or nullptr.
inline const AnimationState* findStateById(const AnimatorStateMachineGraph& g, int id)
{
    for (const auto& s : g.states) if (s.id == id) return &s;
    return nullptr;
}
inline AnimationState* findStateById(AnimatorStateMachineGraph& g, int id)
{
    for (auto& s : g.states) if (s.id == id) return &s;
    return nullptr;
}

HE_API std::string animatorStateMachineToJson(const AnimatorStateMachineGraph& g);
// A state saved without an id gets the next free one, in array order: the same
// file reads to the same ids everywhere, which collaboration relies on.
HE_API bool animatorStateMachineFromJson(const std::string& json, AnimatorStateMachineGraph& out);

// ── Item-level JSON ─────────────────────────────────────────────────────────
// One state / one transition, in EXACTLY the form animatorStateMachineToJson()
// puts into the document's arrays — the document serializers are implemented on
// top of these. Collaboration addresses a single item at a time (CollabDocSync);
// a separate serializer would drift from the on-disk one.
//
// A transition has no id of its own, so the delta layer keys it by a hash of its
// two state ids and the first condition's param rather than by an integer field.
// animationTransitionFromJson also reads the form before condition lists
// (paramName/op/threshold on the transition itself) as a list of one, and the
// form before state ids (fromState/toState, two NAMES), which it looks up in
// `states`: first match, 0 for a name none of them has. Only ids are written.
HE_API std::string animationStateToJson(const AnimationState& s);
HE_API bool        animationStateFromJson(const std::string& json, AnimationState& out);
HE_API std::string animationTransitionToJson(const AnimationTransition& t);
HE_API bool        animationTransitionFromJson(const std::string& json,
                                               const std::vector<AnimationState>& states,
                                               AnimationTransition& out);

} // namespace HE
