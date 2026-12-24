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

enum class TransitionOp : uint8_t { Greater = 0, Less = 1, Equal = 2 };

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
        default:                         return TransitionOp::Greater;
    }
}

struct AnimationState
{
    int         id = 0; // stable id for the GraphEditor canvas (0 = unassigned)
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

// KNOWN WART (deliberately not fixed here): a transition names its endpoints BY
// STATE NAME, not by AnimationState::id. Renaming a state therefore has to
// rewrite every transition that mentions it — a fix-up the EDITOR PANEL owns
// (AnimatorStateMachineEditorPanel), so anything that forgets it silently breaks
// the machine. Migrating to ids is the right fix, but it changes the on-disk
// format (a loader accepting both forms, plus the panel switching to ids), and
// the panel is where most of that work lands — too wide to do as a drive-by.
struct AnimationTransition
{
    std::string  fromState;
    std::string  toState;
    std::string  paramName;
    TransitionOp op        = TransitionOp::Greater;
    float        threshold = 0.5f;
    float        duration  = 0.2f; // crossfade length, seconds
};

struct HE_API AnimatorStateMachineGraph
{
    std::vector<AnimationState>            states;
    std::vector<AnimationTransition>       transitions;
    std::unordered_map<std::string, float> defaultParams;
    // Initial current-state name when an entity first resolves this asset.
    // Empty → the first entry in `states` (if any).
    std::string startState;
};

HE_API std::string animatorStateMachineToJson(const AnimatorStateMachineGraph& g);
// A saved state entirely missing "id" means the WHOLE array predates ids/x/y
// (see AnimatorStateMachineEditorPanel) — the caller decides what to do about
// that (SceneSerializer's old inline-component format already had this same
// migration need and knows how to grid-auto-layout; this parser itself just
// reports whatever it finds, id 0 included).
HE_API bool animatorStateMachineFromJson(const std::string& json, AnimatorStateMachineGraph& out);

// The clips and blend spaces the states play, appended to `out` (no null ids, no duplicates).
// A scene names only the machine, so whoever loads one loads these behind it.
HE_API void animatorStateMachineAssetRefs(const AnimatorStateMachineGraph& g, std::vector<HE::UUID>& out);

// ── Item-level JSON ─────────────────────────────────────────────────────────
// One state / one transition, in EXACTLY the form animatorStateMachineToJson()
// puts into the document's arrays — the document serializers are implemented on
// top of these. Collaboration addresses a single item at a time (CollabDocSync);
// a separate serializer would drift from the on-disk one.
//
// A transition has no id of its own (see the wart note above: it names its
// endpoints by state NAME), so the delta layer keys it by a hash of
// from/to/param rather than by an integer field.
HE_API std::string animationStateToJson(const AnimationState& s);
HE_API bool        animationStateFromJson(const std::string& json, AnimationState& out);
HE_API std::string animationTransitionToJson(const AnimationTransition& t);
HE_API bool        animationTransitionFromJson(const std::string& json, AnimationTransition& out);

} // namespace HE
