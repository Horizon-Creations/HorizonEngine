#include "HorizonCode/HcClassResolve.h"
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <Diagnostics/Logger.h>
#include <Types/TypeRegistry.h>
#include <algorithm>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace HorizonCode {

namespace
{
// An entry point is what a host can start execution at, and therefore what an
// override replaces. Everything else in a graph is body.
bool isEntryPoint(const Node& n)
{
    return n.type == NodeType::Event || n.type == NodeType::FunctionEntry ||
           n.type == NodeType::InputAction;
}

// Two entry points are "the same member" when they are the same KIND with the
// same name — an event and a function may share a name without colliding.
bool sameMember(const Node& a, const Node& b)
{
    return a.type == b.type && !a.s.empty() && a.s == b.s;
}

// Drop `entry` from `g`, plus the nodes only it owns, plus every link that loses
// an endpoint.
//
// For a FunctionEntry that is exact: a function's body is partitioned by
// `subgraph` (assignSubgraphs runs as part of fromJson), so its nodes are known
// precisely.
//
// For an Event it is deliberately only the Event NODE. An event handler's chain
// lives in sub-graph 0 together with every other handler's, and nodes are freely
// shared between them — a Print, a Get Variable, a Branch reached from two
// events. Pruning by reachability would have to subtract what every OTHER entry
// point reaches, and getting that subtraction subtly wrong deletes live nodes
// from the base class. What is left behind is unreachable instead: the
// interpreter only ever enters through an entry point, and the codegen only
// emits from one, so dead nodes cost a little memory and nothing else.
void removeMember(Graph& g, int entryId, NodeType entryType)
{
    // Taken BY VALUE, not as a reference into g.nodes: this function erases
    // from that very vector, and a reference the caller handed in would
    // dangle the moment it did.
    std::unordered_set<int> doomed{ entryId };
    if (entryType == NodeType::FunctionEntry)
    {
        for (const Node& n : g.nodes)
            if (n.subgraph == entryId) doomed.insert(n.id);
        // An overridden function's locals go with it — they are scoped to an
        // entry that is about to stop existing.
        g.variables.erase(std::remove_if(g.variables.begin(), g.variables.end(),
            [&](const Variable& v) { return v.scope == entryId; }), g.variables.end());
    }

    g.nodes.erase(std::remove_if(g.nodes.begin(), g.nodes.end(),
        [&](const Node& n) { return doomed.count(n.id) != 0; }), g.nodes.end());
    g.links.erase(std::remove_if(g.links.begin(), g.links.end(),
        [&](const Link& l) { return doomed.count(l.srcNode) || doomed.count(l.dstNode); }),
        g.links.end());
}

int highestId(const Graph& g)
{
    int hi = g.nextId - 1;
    for (const Node& n : g.nodes) hi = std::max(hi, n.id);
    return hi;
}
} // namespace

void mergeDerivedInto(Graph& base, Graph derived)
{
    // 1. Give the incoming nodes ids that cannot collide with the base's. The
    //    BASE keeps its ids: it was loaded first, and its links already address
    //    them.
    const int shift = highestId(base);
    if (shift > 0)
    {
        for (Node& n : derived.nodes)
        {
            n.id += shift;
            if (n.subgraph) n.subgraph += shift;   // the owning FunctionEntry moved too
        }
        for (Link& l : derived.links) { l.srcNode += shift; l.dstNode += shift; }
        for (Variable& v : derived.variables)
            if (v.scope) v.scope += shift;         // function locals follow their entry
    }

    // 2. Overrides: an incoming entry point whose member the base also declares
    //    replaces it outright. This is the whole of "only the override runs".
    for (const Node& d : derived.nodes)
    {
        if (!isEntryPoint(d)) continue;
        for (const Node& b : base.nodes)
            if (sameMember(b, d)) { removeMember(base, b.id, b.type); break; }
    }

    // 3. Bodies and wires.
    base.nodes.insert(base.nodes.end(), derived.nodes.begin(), derived.nodes.end());
    base.links.insert(base.links.end(), derived.links.begin(), derived.links.end());

    // 4. Variables: a derived declaration of the same name replaces the base's,
    //    which is what shadowing means — one name, one slot in the instance's
    //    store, the nearest declaration's type and default.
    for (Variable& dv : derived.variables)
    {
        // Shadowing is a CLASS-MEMBER concept: only a scope-0 declaration
        // replaces a base member of the same name. Function locals travel with
        // their own (freshly shifted) entry — a base function's local "i" and
        // an unrelated derived local "i" are different slots, not an override.
        if (dv.scope != 0) { base.variables.push_back(std::move(dv)); continue; }
        auto it = std::find_if(base.variables.begin(), base.variables.end(),
                               [&](const Variable& bv)
                               { return bv.scope == 0 && bv.name == dv.name; });
        if (it != base.variables.end()) *it = std::move(dv);
        else                            base.variables.push_back(std::move(dv));
    }

    // 5. Declared events (the class's raise-able interface) union by name.
    for (EventDecl& de : derived.events)
    {
        auto it = std::find_if(base.events.begin(), base.events.end(),
                               [&](const EventDecl& be) { return be.name == de.name; });
        if (it != base.events.end()) *it = std::move(de);
        else                         base.events.push_back(std::move(de));
    }

    base.nextId = highestId(base) + 1;
}

namespace
{
// Walk `key` upwards, collecting each ancestor's graph. Returns root-first, so
// the caller can merge in the order the overrides have to be applied.
struct Ancestry
{
    std::vector<std::string> keysRootFirst;
    std::vector<Graph>       graphsRootFirst;
    std::string              engineBase;
    bool                     ok = false;
};

Ancestry walk(const std::string& key, const ClassLoader& load)
{
    Ancestry out;
    std::vector<std::string> keys;     // leaf → root
    std::vector<Graph>       graphs;
    std::unordered_set<std::string> seen;

    std::string cur = key;
    while (!cur.empty())
    {
        if (!seen.insert(cur).second)
        {
            // A derives from B derives from A. Stop and keep what resolved — a
            // half-resolved class still runs its own logic, which beats hanging
            // or silently producing an empty one.
            HE_LOG_ERROR(HorizonCode, "%s",
                ("HorizonCode: class inheritance cycle at '" + cur +
                 "' — the chain above it is ignored").c_str());
            break;
        }
        std::string json, base;
        if (!load(cur, json, base))
        {
            if (cur == key) return out;   // the class itself is missing: nothing to do
            HE_LOG_ERROR(HorizonCode, "%s",
                ("HorizonCode: base class '" + cur + "' was not found — the chain "
                 "stops there").c_str());
            break;
        }
        Graph g;
        if (!json.empty()) fromJson(json, g);
        keys.push_back(cur);
        graphs.push_back(std::move(g));

        // An engine taxonomy row (or nothing) ends the walk; anything else is
        // another class asset. The two share one string field and cannot
        // collide: an asset path always carries a '/' and a '.hasset'.
        if (base.empty() || findEngineClass(base)) { out.engineBase = base; break; }
        // The bases only a native C++ class has (Engine::Scripting::GameInstance,
        // World::LevelScript, UI::Widget): no taxonomy row, and no asset to look for.
        if (base == "GameInstance" || base == "LevelScript" || base == "Widget") break;
        cur = base;
    }
    if (keys.empty()) return out;

    out.keysRootFirst.assign(keys.rbegin(), keys.rend());
    out.graphsRootFirst.assign(std::make_move_iterator(graphs.rbegin()),
                               std::make_move_iterator(graphs.rend()));
    out.ok = true;
    return out;
}
} // namespace

ResolvedClass resolveClass(const std::string& key, const ClassLoader& load)
{
    ResolvedClass out;
    Ancestry a = walk(key, load);
    if (!a.ok) return out;

    out.engineBase = a.engineBase;
    // Nearest ancestor first, excluding the class itself — the order a Cast
    // reads it in, and the order the add menu offers overrides in.
    // The loop already walks size-2 down to 0, i.e. parent → root, which IS
    // nearest-first — no reversal.
    for (size_t i = a.keysRootFirst.size() - 1; i-- > 0; )
        out.chain.push_back(a.keysRootFirst[i]);

    // The levels are what RUNS: kept apart, root first.
    out.levels = a.graphsRootFirst;
    // And the same chain merged, for the editor's member lists (and for the
    // codegen while it still compiles one class to one C++ class).
    out.graph = a.graphsRootFirst.front();
    for (size_t i = 1; i < a.graphsRootFirst.size(); ++i)
        mergeDerivedInto(out.graph, a.graphsRootFirst[i]);

    // A derived Call Function reaching a base's function needs the mirrored
    // signature, and the merge just brought the two into one graph for the
    // first time.
    syncFunctionSignatures(out.graph);
    out.ok = true;
    return out;
}

std::vector<OverridableMember> overridableMembers(const std::string& key,
                                                  const ClassLoader& load)
{
    std::vector<OverridableMember> out;
    Ancestry a = walk(key, load);
    if (!a.ok) return out;

    // Nearest ancestor first; the class ITSELF is skipped (you do not override
    // your own member, you edit it), and a name already taken by a nearer
    // declaration is not offered again.
    for (size_t i = a.keysRootFirst.size() - 1; i-- > 0; )
    {
        const std::string& from = a.keysRootFirst[i];
        for (const Node& n : a.graphsRootFirst[i].nodes)
        {
            if (!isEntryPoint(n) || !n.overridable || n.s.empty()) continue;
            const bool have = std::any_of(out.begin(), out.end(),
                [&](const OverridableMember& m) { return m.kind == n.type && m.name == n.s; });
            if (have) continue;
            out.push_back({ n.type, n.s, from, n });
        }
    }
    return out;
}

namespace
{
// Which ancestor a level belongs to. `levels` is root-first and ends with the
// class itself; `chain` is nearest-first and excludes it — so level i pairs with
// chain[levels.size() - 2 - i]. Returns "" when the two disagree in length,
// which only a caller that hand-built a ResolvedClass can manage.
std::string classOfLevel(const ResolvedClass& rc, size_t level)
{
    const size_t ancestors = rc.levels.size() - 1;
    if (rc.chain.size() != ancestors || level >= ancestors) return {};
    return rc.chain[ancestors - 1 - level];
}
} // namespace

std::vector<InheritedVariable> inheritedVariables(const ResolvedClass& rc)
{
    std::vector<InheritedVariable> out;
    if (rc.levels.size() < 2) return out;   // nothing above this class

    // Nearest ancestor first, so the first declaration of a name is the one that
    // wins — the same order Runtime::findVarInLevels resolves in.
    for (size_t i = rc.levels.size() - 1; i-- > 0; )
        for (const Variable& v : rc.levels[i].variables)
        {
            // Function-locals live in a call frame, not in the instance store —
            // they are not inherited and cannot collide with anything.
            if (v.scope != 0 || v.name.empty()) continue;
            const bool have = std::any_of(out.begin(), out.end(),
                [&](const InheritedVariable& iv) { return iv.var.name == v.name; });
            if (!have) out.push_back({ v, classOfLevel(rc, i) });
        }
    return out;
}

std::vector<InheritedFunction> inheritedFunctions(const ResolvedClass& rc)
{
    std::vector<InheritedFunction> out;
    if (rc.levels.size() < 2) return out;

    for (size_t i = rc.levels.size() - 1; i-- > 0; )
        for (const Node& n : rc.levels[i].nodes)
        {
            // Public only: a private function is its own class's business, and
            // callFunction refuses to reach one across a class boundary anyway.
            if (n.type != NodeType::FunctionEntry || n.access != 0 || n.s.empty()) continue;
            const bool have = std::any_of(out.begin(), out.end(),
                [&](const InheritedFunction& f) { return f.proto.s == n.s; });
            if (!have) out.push_back({ n, classOfLevel(rc, i) });
        }
    return out;
}

namespace
{
// The content system's answer to "what is this class's graph and base".
ClassLoader contentLoader(ContentManager& cm)
{
    return [&cm](const std::string& key, std::string& json, std::string& base)
    {
        const HorizonCodeClassAsset* a = cm.getHorizonCodeClass(cm.loadAsset(key));
        if (!a) return false;
        json = a->graphJson;
        base = a->baseClass;
        return true;
    };
}
}

namespace
{
// ── The class cache (CORE-303) ───────────────────────────────────────────────
// Every spawn resolved its class from scratch: a JSON parse of each class in
// the chain with all of fromJson's passes, and the merge — about 3 ms and ten
// thousand allocations for a two-level class of 250 nodes, per enemy, per
// projectile. The answer depends on exactly three things: what each class
// asset in the chain holds (graphJson and baseClass), and the struct/enum
// definitions fromJson mirrors pins from. The cache keeps the first two as
// the walk read them and the TypeRegistry generation for the third, and a hit
// re-reads the chain and COMPARES — a string compare per class, no parse.
//
// Validating instead of invalidating is the point. A class changes through
// saveAsset (which no longer goes through hot reload), a hot reload, a
// registerHorizonCodeClass from memory, a project switch, a rename; a base
// class can appear after its derived class was cached. Hooks in each of those
// would be one more list to keep complete. A compare cannot miss one.
//
// Only a clean walk is kept: one that ended at an engine class or at no base.
// A walk that stopped at a missing base or a cycle logged why, and resolving
// it again has to say so again.
//
// An entry is immutable once filed and shared out, so a hit takes a reference
// count under the lock, not a copy of every class's JSON.
struct CachedClass
{
    struct Link { std::string key, graphJson, baseClass; };
    std::vector<Link> chain;   // leaf first, as walked
    uint64_t          types = 0;
    ResolvedClass     resolved;
};

std::mutex& cacheMutex()
{
    static std::mutex m;
    return m;
}
// By class path. One process may hold several ContentManagers (tests, the
// editor's preview of another project); an entry of another one simply fails
// the compare and is replaced.
std::unordered_map<std::string, std::shared_ptr<const CachedClass>>& classCache()
{
    static std::unordered_map<std::string, std::shared_ptr<const CachedClass>> c;
    return c;
}

// Does the content system still hold exactly what `c` was resolved from?
// Each asset is compared the moment it is fetched: the next loadAsset may move
// the pool it lives in.
bool chainUnchanged(ContentManager& cm, const CachedClass& c)
{
    if (c.types != HE::TypeRegistry::instance().generation()) return false;
    for (const CachedClass::Link& l : c.chain)
    {
        const HorizonCodeClassAsset* a = cm.getHorizonCodeClass(cm.loadAsset(l.key));
        if (!a || a->graphJson != l.graphJson || a->baseClass != l.baseClass) return false;
    }
    return true;
}
} // namespace

ResolvedClass resolveClassAsset(ContentManager& cm, const std::string& classPath)
{
    {
        std::shared_ptr<const CachedClass> hit;
        {
            std::lock_guard<std::mutex> lk(cacheMutex());
            auto it = classCache().find(classPath);
            if (it != classCache().end()) hit = it->second;
        }
        // Checked outside the lock: the loads may log, and a log sink may well
        // resolve a class of its own.
        if (hit && chainUnchanged(cm, *hit)) return hit->resolved;
    }

    // A miss: walk it for real, writing down what the walk read. The
    // generation is taken BEFORE the walk: a struct the walk's own loads
    // register then makes the entry stale at once, which is the safe side.
    auto entry = std::make_shared<CachedClass>();
    entry->types = HE::TypeRegistry::instance().generation();
    bool clean = true;
    const ClassLoader load = contentLoader(cm);
    ResolvedClass rc = resolveClass(classPath,
        [&](const std::string& key, std::string& json, std::string& base)
        {
            if (!load(key, json, base)) { clean = false; return false; }
            entry->chain.push_back({ key, json, base });
            return true;
        });
    // Clean = it ended where a class chain is meant to end. A cycle ends on a
    // base that is another class asset already walked.
    if (!clean || !rc.ok || entry->chain.empty()) return rc;
    const std::string& lastBase = entry->chain.back().baseClass;
    if (!lastBase.empty() && !findEngineClass(lastBase)) return rc;
    entry->resolved = rc;
    std::lock_guard<std::mutex> lk(cacheMutex());
    classCache()[classPath] = std::move(entry);
    return rc;
}

std::vector<OverridableMember> overridableMembersOf(ContentManager& cm,
                                                    const std::string& classPath)
{
    return overridableMembers(classPath, contentLoader(cm));
}

} // namespace HorizonCode
