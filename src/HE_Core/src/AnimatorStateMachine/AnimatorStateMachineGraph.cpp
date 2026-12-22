#include "AnimatorStateMachine/AnimatorStateMachineGraph.h"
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
    nlohmann::json conditions = nlohmann::json::array();
    for (const AnimationCondition& c : t.conditions)
        conditions.push_back({ { "param", c.paramName }, { "op", static_cast<int>(c.op) },
                               { "threshold", c.threshold } });
    return { { "fromState", t.fromState }, { "toState", t.toState },
             { "conditions", std::move(conditions) }, { "duration", t.duration },
             { "fromAnyState", t.fromAnyState }, { "hasExitTime", t.hasExitTime },
             { "exitTime", t.exitTime }, { "interruption", static_cast<int>(t.interruption) } };
}

AnimationCondition conditionFromJsonObj(const nlohmann::json& cj, const char* paramKey)
{
    AnimationCondition c;
    c.paramName = cj.value(paramKey, std::string());
    // Guarded, not a blind cast — see transitionOpFromInt's note in the header.
    c.op        = transitionOpFromInt(cj.value("op", 0));
    c.threshold = cj.value("threshold", 0.5f);
    return c;
}

void transitionFromJsonObj(const nlohmann::json& tj, AnimationTransition& t)
{
    t.fromState = tj.value("fromState", std::string());
    t.toState   = tj.value("toState",   std::string());
    t.duration  = tj.value("duration",  0.2f);
    // Absent = what a transition did before these existed.
    t.fromAnyState = tj.value("fromAnyState", false);
    t.hasExitTime  = tj.value("hasExitTime", false);
    t.exitTime     = tj.value("exitTime", 0.9f);
    t.interruption = interruptionFromInt(tj.value("interruption", 0));
    t.conditions.clear();
    if (auto cs = tj.find("conditions"); cs != tj.end() && cs->is_array())
    {
        // A non-object entry stays as an unnamed condition (never true): dropping
        // it would make the AND list easier to pass than what was written.
        for (const auto& cj : *cs)
            t.conditions.push_back(cj.is_object() ? conditionFromJsonObj(cj, "param")
                                                  : AnimationCondition{});
    }
    // Saved before condition lists: one condition, spelled on the transition.
    else if (!tj.value("paramName", std::string()).empty())
        t.conditions.push_back(conditionFromJsonObj(tj, "paramName"));
}
} // namespace

std::string animatorStateMachineToJson(const AnimatorStateMachineGraph& g)
{
    nlohmann::json j;
    j["version"]    = 2;
    j["startState"] = g.startState;

    for (const auto& s : g.states) j["states"].push_back(stateToJsonObj(s));
    if (g.states.empty()) j["states"] = nlohmann::json::array();

    for (const auto& t : g.transitions) j["transitions"].push_back(transitionToJsonObj(t));
    if (g.transitions.empty()) j["transitions"] = nlohmann::json::array();

    nlohmann::json params = nlohmann::json::object();
    for (const auto& [k, v] : g.defaultParams) params[k] = v;
    j["defaultParams"] = params;

    nlohmann::json types = nlohmann::json::object();
    for (const auto& [k, v] : g.paramTypes) types[k] = static_cast<int>(v);
    j["paramTypes"] = types;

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

    if (auto p = j.find("paramTypes"); p != j.end() && p->is_object())
        for (auto it = p->begin(); it != p->end(); ++it)
        {
            g.paramTypes[it.key()] = paramTypeFromInt(it.value().get<int>());
            g.defaultParams.try_emplace(it.key(), 0.0f); // a typed parameter exists
        }

    out = std::move(g);
    return true;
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
