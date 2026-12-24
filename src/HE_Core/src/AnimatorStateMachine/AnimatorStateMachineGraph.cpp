#include "AnimatorStateMachine/AnimatorStateMachineGraph.h"
#include <algorithm>
#include <cstdint>

#include <GraphCommon/GraphJson.h>
#include <nlohmann/json.hpp>

namespace HE
{

// transitionOpFromInt (the out-of-range `op` guard used below) now lives in
// AnimatorStateMachineGraph.h next to the enum — SceneSerializer's legacy
// migration path reads the same field and needs the same guard.

// The item writers/readers come first; the document serializers are assembled
// from them, so the per-item form collaboration sends (CollabDocSync) and the
// on-disk form cannot drift apart.
namespace
{
nlohmann::json stateToJsonObj(const AnimationState& s)
{
    return { { "id", s.id }, { "name", s.name },
             { "clipId", HE::graph::uuidToJson(s.clipId) },
             { "blendSpaceId", HE::graph::uuidToJson(s.blendSpaceId) },
             { "looping", s.looping }, { "x", s.x }, { "y", s.y } };
}

void stateFromJsonObj(const nlohmann::json& sj, AnimationState& s)
{
    s.id   = sj.value("id", 0);
    s.name = sj.value("name", std::string());
    if (auto c = sj.find("clipId"); c != sj.end()) s.clipId = HE::graph::uuidFromJson(*c);
    // Absent in every graph saved before blend spaces existed, which is exactly
    // what "keeps its clip" reads as: a null id, and clipId wins.
    if (auto b = sj.find("blendSpaceId"); b != sj.end()) s.blendSpaceId = HE::graph::uuidFromJson(*b);
    s.looping = sj.value("looping", true);
    s.x = sj.value("x", 0.0f);
    s.y = sj.value("y", 0.0f);
}

nlohmann::json transitionToJsonObj(const AnimationTransition& t)
{
    return { { "fromState", t.fromState }, { "toState", t.toState },
             { "paramName", t.paramName }, { "op", static_cast<int>(t.op) },
             { "threshold", t.threshold }, { "duration", t.duration } };
}

void transitionFromJsonObj(const nlohmann::json& tj, AnimationTransition& t)
{
    t.fromState = tj.value("fromState", std::string());
    t.toState   = tj.value("toState",   std::string());
    t.paramName = tj.value("paramName", std::string());
    // Guarded, not a blind cast — see transitionOpFromInt's note in the header.
    t.op        = transitionOpFromInt(tj.value("op", 0));
    t.threshold = tj.value("threshold", 0.5f);
    t.duration  = tj.value("duration",  0.2f);
}
} // namespace

std::string animatorStateMachineToJson(const AnimatorStateMachineGraph& g)
{
    nlohmann::json j;
    j["version"]    = 1;
    j["startState"] = g.startState;

    for (const auto& s : g.states) j["states"].push_back(stateToJsonObj(s));
    if (g.states.empty()) j["states"] = nlohmann::json::array();

    for (const auto& t : g.transitions) j["transitions"].push_back(transitionToJsonObj(t));
    if (g.transitions.empty()) j["transitions"] = nlohmann::json::array();

    nlohmann::json params = nlohmann::json::object();
    for (const auto& [k, v] : g.defaultParams) params[k] = v;
    j["defaultParams"] = params;

    return j.dump();
}

bool animatorStateMachineFromJson(const std::string& json, AnimatorStateMachineGraph& out)
{
    nlohmann::json j;
    if (!HE::graph::parseGraphObject(json, j)) return false;

    AnimatorStateMachineGraph g;
    g.startState = j.value("startState", std::string());

    for (const auto& sj : j.value("states", nlohmann::json::array()))
    {
        AnimationState s;
        stateFromJsonObj(sj, s);
        g.states.push_back(std::move(s));
    }

    for (const auto& tj : j.value("transitions", nlohmann::json::array()))
    {
        AnimationTransition t;
        transitionFromJsonObj(tj, t);
        g.transitions.push_back(std::move(t));
    }

    if (auto p = j.find("defaultParams"); p != j.end() && p->is_object())
        for (auto it = p->begin(); it != p->end(); ++it)
            g.defaultParams[it.key()] = it.value().get<float>();

    out = std::move(g);
    return true;
}

void animatorStateMachineAssetRefs(const AnimatorStateMachineGraph& g, std::vector<HE::UUID>& out)
{
    auto add = [&out](const HE::UUID& id)
    {
        if (id == HE::UUID{}) return;
        if (std::find(out.begin(), out.end(), id) == out.end()) out.push_back(id);
    };
    for (const AnimationState& s : g.states)
    {
        add(s.clipId);
        add(s.blendSpaceId);
    }
}

// ── Item-level JSON, public (collaboration addresses single items) ──────────
std::string animationStateToJson(const AnimationState& s) { return stateToJsonObj(s).dump(); }
std::string animationTransitionToJson(const AnimationTransition& t)
{
    return transitionToJsonObj(t).dump();
}

bool animationStateFromJson(const std::string& json, AnimationState& out)
{
    nlohmann::json j;
    if (!HE::graph::parseGraphObject(json, j)) return false;
    stateFromJsonObj(j, out);
    return true;
}

bool animationTransitionFromJson(const std::string& json, AnimationTransition& out)
{
    nlohmann::json j;
    if (!HE::graph::parseGraphObject(json, j)) return false;
    transitionFromJsonObj(j, out);
    return true;
}

} // namespace HE
