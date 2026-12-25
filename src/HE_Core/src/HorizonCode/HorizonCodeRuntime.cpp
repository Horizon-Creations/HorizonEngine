#include "HorizonCode/HorizonCodeRuntime.h"
#include "HorizonCode/HcCompiledLoader.h"   // restoreCompiled: a reloaded library's classes
#include <cstdint>
#include <Diagnostics/Logger.h>
#include <Types/TypeRegistry.h>   // Pull on Construct: struct member lookup
#include <algorithm>
#include <unordered_set>
#include <vector>

namespace HorizonCode {

namespace {
// A HorizonCode runtime error (null reference, missing member, …). Logged at
// Error so it surfaces in the game log AND the editor's post-PIE report — the
// equivalent of Unreal's "Accessed None". Called only while a graph is executing
// (PIE / the shipped game), never at edit time.
void hcError(const std::string& msg)   { HE_LOG_ERROR(HorizonCode, "%s",   ("HorizonCode: " + msg).c_str()); }
void hcWarn (const std::string& msg)   { HE_LOG_WARN(HorizonCode, "%s", ("HorizonCode: " + msg).c_str()); }

// The compiled counterpart to Graph::findVariable — locals never appear in
// varInfos, so (unlike the interpreted path) no scope check is needed here.
const CompiledVarInfo* findVarInfo(const CompiledInstance& c, const std::string& name)
{
    for (const auto& vi : c.varInfos())
        if (name == vi.name) return &vi;
    return nullptr;
}

// A variable's declaration anywhere in the instance's chain, searched LEAF
// FIRST: a derived declaration is the one that answers, and only when nothing
// derived declares it does a base class's reach the caller. Null = no level
// declares it.
const Variable* findVarInLevels(const std::vector<Graph>& levels, const std::string& name)
{
    for (auto lv = levels.rbegin(); lv != levels.rend(); ++lv)
        if (const Variable* v = lv->findVariable(name)) return v;
    return nullptr;
}
}

void Runtime::purgeDoomed()
{
    for (const InstanceId id : m_doomed) m_insts.erase(id);
    m_doomed.clear();
}

Runtime::Inst* Runtime::find(InstanceId id)
{
    if (m_doomed.count(id)) return nullptr;      // logically gone, body pending free
    auto it = m_insts.find(id);
    return it != m_insts.end() ? &it->second : nullptr;
}
const Runtime::Inst* Runtime::find(InstanceId id) const
{
    if (m_doomed.count(id)) return nullptr;      // logically gone, body pending free
    auto it = m_insts.find(id);
    return it != m_insts.end() ? &it->second : nullptr;
}

InstanceId Runtime::elementRef(InstanceId owner, int elem)
{
    if (!owner || !find(owner)) return 0;
    const uint64_t key = (uint64_t(owner) << 32) | uint32_t(elem);
    if (auto it = m_elementHandles.find(key); it != m_elementHandles.end()) return it->second;
    m_elementSlots.push_back({ owner, elem });
    const InstanceId h = kElementRefBit | InstanceId(m_elementSlots.size());
    m_elementHandles.emplace(key, h);
    return h;
}

const Runtime::ElementSlot* Runtime::elementSlot(InstanceId h) const
{
    if (!isElementRef(h)) return nullptr;
    const size_t i = size_t(h & ~kElementRefBit);
    if (i == 0 || i > m_elementSlots.size()) return nullptr;
    const ElementSlot& s = m_elementSlots[i - 1];
    return find(s.owner) ? &s : nullptr;
}

InstanceId Runtime::add(Graph graph, HostBindings bindings, ClassIdentity cls)
{
    std::vector<Graph> one;
    one.push_back(std::move(graph));
    return addLevels(std::move(one), std::move(bindings), std::move(cls));
}

InstanceId Runtime::addLevels(std::vector<Graph> levels, HostBindings bindings, ClassIdentity cls)
{
    return registerLevels(std::move(levels), std::move(bindings), std::move(cls), /*pull=*/true);
}

InstanceId Runtime::registerLevels(std::vector<Graph> levels, HostBindings bindings,
                                   ClassIdentity cls, bool pull)
{
    const InstanceId id = m_next++;
    Inst inst;
    inst.levels = std::move(levels);
    if (inst.levels.empty()) inst.levels.emplace_back();   // always at least one
    inst.host   = std::move(bindings);
    inst.cls    = std::move(cls);
    // Seed the private variable store from the graph's declared defaults so
    // GetVariable reads a valid value even before the first SetVariable.
    // Function-locals (scope != 0) live in the Runner's call frames, not here.
    //
    // Seeded ROOT FIRST, so a derived declaration of the same name overwrites the
    // base's — which is what the leaf-most rule means for a starting value.
    for (const Graph& g : inst.levels)
        for (const auto& var : g.variables)
            if (var.scope == 0) inst.vars[var.name] = variableDefaultValue(var);

    // The migration hint for graphs written while Create Widget still showed
    // its widget by itself (docs/he-apps-release-notes.md). Deliberately a
    // warning and not a repair: rewriting a graph as it loads is a change to
    // somebody's project that nobody watched happen. Said ONCE per class — a
    // class spawned two hundred times has one thing wrong with it, not two
    // hundred. An instance with no class key (the level script, the
    // GameInstance) is registered by the host and arrives once anyway, so it
    // is not deduplicated: there is no name to file it under, and filing them
    // all under the empty one would silence every host graph but the first.
    if (inst.cls.key.empty() || m_unshownWidgetWarned.insert(inst.cls.key).second)
        for (const Graph& g : inst.levels)
            for (int nodeId : widgetCreatorsWithoutShow(g))
            {
                const Node* n = g.findNode(nodeId);
                hcWarn("'" + (inst.cls.key.empty() ? std::string("<graph>") : inst.cls.key)
                       + "': Create Widget (node " + std::to_string(nodeId) + ", "
                       + (n && !n->s.empty() ? n->s : std::string("no asset"))
                       + ") creates a HIDDEN widget and nothing shows it - wire its "
                         "Widget output into a Show Widget");
            }

    inst.creator = m_creatorStack.empty() ? 0 : m_creatorStack.back();
    m_insts.emplace(id, std::move(inst));
    // LAST, after the defaults are seeded and before the caller can fire
    // anything — the one point every kind of instance passes through
    // (design §2.4). Hosts fire PreConstruct/Construct/BeginPlay afterwards.
    watchDeclared(id);   // Notify on Change: every instance, the Game Instance too
    if (pull) pullOnConstruct(id);
    return id;
}

InstanceId Runtime::addCompiled(CompiledPtr inst, HostBindings bindings, ClassIdentity cls)
{
    return registerCompiled(std::move(inst), std::move(bindings), std::move(cls), /*pull=*/true);
}

InstanceId Runtime::registerCompiled(CompiledPtr inst, HostBindings bindings,
                                     ClassIdentity cls, bool pull)
{
    if (!inst) return 0;
    // A generated class already carries its own identity, so a caller that has
    // nothing to add gets it filled in here rather than having to restate what
    // the compiled backend would answer anyway. An explicitly passed value wins
    // — the level script and the GameInstance are keyed by the host, not by the
    // asset path the codegen happened to use.
    if (cls.key.empty())       cls.key       = inst->classKey()      ? inst->classKey()      : "";
    if (cls.baseClass.empty()) cls.baseClass = inst->baseClassKey()  ? inst->baseClassKey()  : "";
    if (cls.chain.empty())
        for (const char* a : inst->classChain())
            if (a) cls.chain.emplace_back(a);

    const InstanceId id = m_next++;
    Inst rec;
    rec.compiled = std::move(inst);
    rec.host     = std::move(bindings);
    rec.cls      = std::move(cls);
    rec.creator  = m_creatorStack.empty() ? 0 : m_creatorStack.back();
    auto [it, ok] = m_insts.emplace(id, std::move(rec));
    // No var seeding: the generated constructor initializes its members to the
    // declared defaults. Wire the same Context the interpreter would get.
    it->second.compiled->bindContext(makeContext(id));
    // Same place in the sequence as for an interpreted instance: after the
    // defaults (the member initialisers) and the Context, before any event.
    watchDeclared(id);   // Notify on Change: every instance, the Game Instance too
    if (pull) pullOnConstruct(id);
    return id;
}

// ── Pull on Construct (design §2.5) ─────────────────────────────────────────
namespace {
// One pulling variable, as either backend declares it.
struct PullSpec { std::string name, src, var, member, cls; bool bind = false; std::string ref; };
}

PullFailure Runtime::readPullSource(InstanceId src, const std::string& var,
                                    const std::string& member, Value& out) const
{
    // Its PUBLIC instance variable — the same door Get (Ref) uses, so a
    // variable nobody may read through a reference is not pullable either.
    const Inst* si = find(src);
    if (!si) return PullFailure::NoPublicVariable;
    bool visible = false;
    if (si->compiled)
    {
        const CompiledVarInfo* vi = findVarInfo(*si->compiled, var);
        visible = vi && vi->access == 0;
    }
    else
    {
        const Variable* v = findVarInLevels(si->levels, var);
        visible = v && v->access == 0 && v->scope == 0;
    }
    if (!visible) return PullFailure::NoPublicVariable;
    out = getVariable(src, var);
    if (member.empty()) return PullFailure::None;

    // Optionally one field of it. findField follows formerNames, so a member
    // renamed in the struct keeps being found.
    HE::StructDef def;
    if (out.type != PinType::Struct || out.isArray) return PullFailure::NotAStruct;
    if (!HE::TypeRegistry::instance().getStruct(out.typeName, def)) return PullFailure::NoSuchMember;
    const HE::StructField* f = def.findField(member);
    if (!f || (size_t)(f - def.fields.data()) >= out.items.size()) return PullFailure::NoSuchMember;
    Value field = out.items[(size_t)(f - def.fields.data())];
    out = std::move(field);
    return PullFailure::None;
}

void Runtime::pullOnConstruct(InstanceId id)
{
    Inst* inst = find(id);
    if (!inst) return;

    // Which variables pull. The LEAF-MOST declaration decides, as for
    // Replicated: a derived class that re-declares a variable without a pull
    // takes it out, one with another source replaces the base's.
    std::vector<PullSpec> specs;
    auto report = [&specs](PullSpec s)
    {
        for (PullSpec& o : specs)
            if (o.name == s.name) { o = std::move(s); return; }
        specs.push_back(std::move(s));
    };
    if (inst->compiled)
    {
        auto str = [](const char* p) { return p ? std::string(p) : std::string(); };
        for (const auto& vi : inst->compiled->varInfos())
            report({ str(vi.name), str(vi.pullSource), str(vi.pullVar), str(vi.pullMember),
                     str(vi.pullClass), vi.bindTo, str(vi.pullRef) });
    }
    else
        for (const Graph& g : inst->levels)
            for (const Variable& v : g.variables)
                if (v.scope == 0)
                    report({ v.name, v.pullSource, v.pullVar, v.pullMember, v.pullClass,
                             v.bindTo, v.pullRef });
    specs.erase(std::remove_if(specs.begin(), specs.end(),
                               [](const PullSpec& s) { return s.src.empty() || s.var.empty(); }),
                specs.end());
    if (specs.empty()) return;

    const InstanceId creator = inst->creator;
    const std::string clsKey = inst->cls.key.empty() ? std::string("<graph>") : inst->cls.key;
    std::vector<PullOutcome> outcomes;
    for (const PullSpec& s : specs)
    {
        // Bind To (plan §3.1): every bound spec becomes a binding here, in the
        // pass that knows its source and what was pulled from it.
        Binding bind;
        if (s.bind)
        {
            bind.owner = id;
            bind.name = s.name;
            bind.src = s.src; bind.var = s.var; bind.member = s.member;
            bind.cls = s.cls; bind.ref = s.ref;
            bind.clsKey = clsKey;
        }
        // A reference source pulls nothing at registration — the Ref still
        // holds its default (null) — and that is no failure, so no outcome and
        // no warning. Its first value comes with the first compare after the
        // reference points somewhere (§3.2). Without Bind To it is no state the
        // loader lets through; one that arrives anyway (hand-built graph) is
        // skipped the same quiet way.
        if (s.src == kPullFromRef)
        {
            if (s.bind && !s.ref.empty()) m_bindings.push_back(std::move(bind));
            continue;
        }

        PullOutcome out;
        out.name = s.name;
        std::string detail;
        Value val;
        auto fail = [&](PullFailure why) { out.why = why; };

        // 1. The source instance.
        InstanceId src = 0;
        if (s.src == kPullFromGameInstance)
        {
            src = m_gameInstance;
            if (!src || !find(src)) fail(PullFailure::NoGameInstance);
        }
        else if (s.src == kPullFromCreator)
        {
            src = creator;
            if (!src) fail(PullFailure::NoCreator);
            else if (!find(src)) fail(PullFailure::CreatorGone);
            else if (!s.cls.empty() && !instanceIsA(src, s.cls))
            {
                fail(PullFailure::CreatorWrongClass);
                detail = s.cls;
            }
        }
        else
            fail(PullFailure::UnknownSource);

        // 2./3. Its public instance variable, optionally one struct field of it
        //    (readPullSource, shared with Bind To's compare).
        if (out.why == PullFailure::None)
            fail(readPullSource(src, s.var, s.member, val));

        // 4. Shape against the target. The target's current value IS its
        //    declared default here, and serves as the declaration for both
        //    backends (a CompiledVarInfo carries no typeName to ask).
        if (out.why == PullFailure::None)
        {
            const Value shape = getVariable(id, s.name);
            if (!pullValuesCompatible(val, shape))
            {
                fail(PullFailure::TypeMismatch);
                pullShapesCompatible(val.type, val.kind(), val.keyType, val.typeName,
                                     shape.type, shape.kind(), shape.keyType, shape.typeName,
                                     &detail);
            }
            else
            {
                // A copy: Value holds containers and structs by value, so a
                // pulled array does not change with the source's. A Ref still
                // names the same object, which is the point of pulling one.
                setVariable(id, s.name, pullConvert(val, shape));
                out.pulled = true;
            }
        }

        if (!out.pulled)
        {
            // Nothing is written — the default is already there, and it IS the
            // fallback. Warned once per (class, variable, reason) and session.
            out.reason = pullFailureText(out.why, s.src, s.var, s.member, detail);
            const std::string key = clsKey + "|" + s.name + "|" + std::to_string((int)out.why);
            if (m_pullWarned.insert(key).second)
                hcWarn("Pull on Construct: '" + clsKey + "." + s.name + "' - " + out.reason +
                       "; default used");
            // A bound variable whose pull failed would say the same thing again
            // at its first compare; this line already said it.
            if (s.bind)
                m_pullWarned.insert("bind|" + key);
        }
        if (s.bind)
        {
            // Start value (§3.1): a successful pull IS the first compare, so the
            // first exchangeState sees "unchanged" and writes nothing — a spawn
            // or hot-reload value set after this stays until the source moves.
            // A failed pull leaves no shadow, and the first compare that can
            // resolve the source writes.
            if (out.pulled)
            {
                bind.boundTo = src;
                bind.sourceShadow = val;
                bind.haveShadow = true;
            }
            else
                bind.why = out.why;
            m_bindings.push_back(std::move(bind));
        }
        outcomes.push_back(std::move(out));
    }
    // Re-found: setVariable cannot add instances, but nothing here should rely
    // on a pointer taken before a call that reaches into another instance.
    if (Inst* again = find(id)) again->pulls = std::move(outcomes);
}

std::vector<Runtime::PullOutcome> Runtime::pulledVariablesOf(InstanceId id) const
{
    const Inst* i = find(id);
    return i ? i->pulls : std::vector<PullOutcome>{};
}

InstanceId Runtime::creatorOf(InstanceId id) const
{
    const Inst* i = find(id);
    return i ? i->creator : 0;
}

// ── Bind To (docs/bind-to-variable-binding-plan.md §3) ──────────────────────
InstanceId Runtime::resolveBindSource(const Binding& b, PullFailure& why) const
{
    why = PullFailure::None;
    if (b.src == kPullFromGameInstance)
    {
        // Looked up afresh every time: a Game Instance replaced at play start
        // is another instance, and the binding follows it.
        if (!m_gameInstance || !find(m_gameInstance)) { why = PullFailure::NoGameInstance; return 0; }
        return m_gameInstance;
    }
    if (b.src == kPullFromCreator)
    {
        const Inst* o = find(b.owner);
        const InstanceId c = o ? o->creator : 0;
        if (!c)       { why = PullFailure::NoCreator;   return 0; }
        if (!find(c)) { why = PullFailure::CreatorGone; return 0; }
        if (!b.cls.empty() && !instanceIsA(c, b.cls)) { why = PullFailure::CreatorWrongClass; return 0; }
        return c;
    }
    if (b.src == kPullFromRef)
    {
        // The reference must be a scalar Ref INSTANCE variable of the owner's
        // class, at any level (a derived class may bind through an inherited
        // one; the loader could not check that, so this is where it is).
        const Inst* o = find(b.owner);
        if (!o) { why = PullFailure::NoRefVariable; return 0; }
        bool isRef = false;
        if (o->compiled)
        {
            const CompiledVarInfo* vi = findVarInfo(*o->compiled, b.ref);
            isRef = vi && vi->type == PinType::Ref && !vi->isArray;
        }
        else
        {
            const Variable* v = findVarInLevels(o->levels, b.ref);
            isRef = v && v->scope == 0 && v->type == PinType::Ref && !v->isArray;
        }
        if (!isRef) { why = PullFailure::NoRefVariable; return 0; }
        const InstanceId target = getVariable(b.owner, b.ref).ref;
        if (!target) return 0;                       // not assigned yet: waiting, not failing
        if (!find(target)) { why = PullFailure::RefTargetGone; return 0; }
        return target;
    }
    why = PullFailure::UnknownSource;
    return 0;
}

int Runtime::exchangeState()
{
    if (m_bindings.empty() && m_watched.empty()) return 0;
    int writes = 0;
    int changeBudget = kMaxChangeFires;

    // The binding rests: the variable keeps its last value, and the first
    // compare that can resolve the source again writes, whatever the value.
    // Warned once per (class, variable, reason) and session; a null reference
    // is an ordinary state ("not assigned yet") and rests without a word.
    auto rest = [this](Binding& b, PullFailure why, const std::string& detail)
    {
        b.boundTo = 0;
        b.haveShadow = false;
        b.why = why;
        if (why == PullFailure::None) return;
        const std::string key = "bind|" + b.clsKey + "|" + b.name + "|" + std::to_string((int)why);
        if (m_pullWarned.insert(key).second)
            hcWarn("Bind To: '" + b.clsKey + "." + b.name + "' - " +
                   pullFailureText(why, b.src, b.var, b.member, detail, b.ref) +
                   "; keeps its last value");
    };

    int round = 0;
    for (; round < kMaxBindRounds; ++round)
    {
        bool changedAny = false;
        // By index, re-checked every pass: nothing below runs a script today,
        // but the change notification that follows (plan §4) will, and a
        // handler may register or remove instances — and with them bindings.
        for (size_t i = 0; i < m_bindings.size(); ++i)
        {
            if (!find(m_bindings[i].owner)) continue;
            PullFailure why = PullFailure::None;
            const InstanceId src = resolveBindSource(m_bindings[i], why);
            Binding& b = m_bindings[i];
            if (!src) { rest(b, why, why == PullFailure::CreatorWrongClass ? b.cls : std::string()); continue; }

            Value val;
            if (const PullFailure r = readPullSource(src, b.var, b.member, val); r != PullFailure::None)
            { rest(b, r, {}); continue; }
            // Only a MOVE writes: the value, or which instance it comes from.
            if (src == b.boundTo && b.haveShadow && valuesEqual(val, b.sourceShadow)) continue;

            const Value shape = getVariable(b.owner, b.name);
            if (!pullValuesCompatible(val, shape))
            {
                std::string detail;
                pullShapesCompatible(val.type, val.kind(), val.keyType, val.typeName,
                                     shape.type, shape.kind(), shape.keyType, shape.typeName,
                                     &detail);
                rest(b, PullFailure::TypeMismatch, detail);
                continue;
            }
            b.boundTo = src;
            b.sourceShadow = val;
            b.haveShadow = true;
            b.why = PullFailure::None;
            // A push over a binding always reports (§4.2), the first one too:
            // a watched target without a baseline gets the value it is about
            // to lose as one.
            if (Watched* w = findWatched(b.owner, b.name); w && !w->baselined)
            {
                w->shadow = shape;
                w->baselined = true;
            }
            // A copy, as for the pull: containers and structs are values.
            setVariable(b.owner, b.name, pullConvert(val, shape));
            changedAny = true;
            ++writes;
        }
        // Phase 2 (§4.2): report what moved — through a binding above, or
        // through anything else since the last compare. Its handlers may move
        // bound sources again, so a report keeps the rounds going.
        if (reportChanges(changeBudget) > 0)
        {
            changedAny = true;
            ++writes;   // a handler ran: an event-driven host redraws
        }
        if (!changedAny) break;
    }
    if (round == kMaxBindRounds && m_pullWarned.insert("bind|cycle").second)
        hcWarn("Bind To: bindings still moving after " + std::to_string(kMaxBindRounds) +
               " rounds - a cycle (A bound to B bound to A)? The rest follows next frame");
    return writes;
}

std::vector<Runtime::BindOutcome> Runtime::boundVariablesOf(InstanceId id) const
{
    std::vector<BindOutcome> out;
    for (const Binding& b : m_bindings)
        if (b.owner == id) out.push_back({ b.name, b.src, b.boundTo, b.why });
    return out;
}

// ── Notify on Change (docs/bind-to-variable-binding-plan.md §4) ─────────────
void Runtime::watchDeclared(InstanceId id)
{
    const Inst* inst = find(id);
    if (!inst) return;
    // Leaf-most declaration decides, as for the pull: names cannot repeat
    // across levels, so "any level says notify" is the same thing.
    std::vector<std::string> names;
    if (inst->compiled)
    {
        for (const auto& vi : inst->compiled->varInfos())
            if (vi.notifyChange && vi.name) names.emplace_back(vi.name);
    }
    else
        for (const Graph& g : inst->levels)
            for (const Variable& v : g.variables)
                if (v.scope == 0 && v.notifyChange) names.push_back(v.name);
    for (std::string& n : names)
    {
        Watched w;
        w.owner = id;
        w.name = std::move(n);
        w.declared = true;
        m_watched.push_back(std::move(w));
    }
}

Runtime::Watched* Runtime::findWatched(InstanceId owner, const std::string& name)
{
    for (Watched& w : m_watched)
        if (w.owner == owner && w.name == name) return &w;
    return nullptr;
}

bool Runtime::watch(InstanceId owner, const std::string& var, uint64_t token)
{
    // Public instance variables only — the door Get (Ref) uses.
    if (!isPublicVariable(owner, var)) return false;
    Watched* w = findWatched(owner, var);
    if (!w)
    {
        Watched n;
        n.owner = owner;
        n.name = var;
        m_watched.push_back(std::move(n));
        w = &m_watched.back();
    }
    if (std::find(w->tokens.begin(), w->tokens.end(), token) == w->tokens.end())
        w->tokens.push_back(token);
    return true;
}

void Runtime::unwatch(InstanceId owner, const std::string& var, uint64_t token)
{
    for (Watched& w : m_watched)
        if (w.owner == owner && w.name == var)
            w.tokens.erase(std::remove(w.tokens.begin(), w.tokens.end(), token), w.tokens.end());
    m_watched.erase(std::remove_if(m_watched.begin(), m_watched.end(),
        [](const Watched& w){ return !w.declared && w.tokens.empty(); }), m_watched.end());
}

void Runtime::unwatch(uint64_t token)
{
    unwatchIf([token](uint64_t t){ return t == token; });
}

void Runtime::unwatchIf(const std::function<bool(uint64_t token)>& drop)
{
    for (Watched& w : m_watched)
        w.tokens.erase(std::remove_if(w.tokens.begin(), w.tokens.end(), drop), w.tokens.end());
    m_watched.erase(std::remove_if(m_watched.begin(), m_watched.end(),
        [](const Watched& w){ return !w.declared && w.tokens.empty(); }), m_watched.end());
}

int Runtime::reportChanges(int& budget)
{
    int fires = 0;
    // By index and re-read after every handler: a handler may write, create,
    // destroy (remove() erases entries) or watch — nothing here may hold a
    // reference into m_watched across a call out.
    for (size_t i = 0; i < m_watched.size(); ++i)
    {
        const InstanceId owner = m_watched[i].owner;
        if (!find(owner)) continue;
        Value now = getVariable(owner, m_watched[i].name);
        Watched& w = m_watched[i];
        if (!w.baselined) { w.shadow = std::move(now); w.baselined = true; continue; }
        if (valuesEqual(now, w.shadow)) continue;
        if (budget <= 0)
        {
            if (m_pullWarned.insert("notify|budget").second)
                hcWarn("Notify on Change: more than " + std::to_string(kMaxChangeFires) +
                       " change reports in one frame - an OnChanged_ handler feeding another?"
                       " The rest follows next frame");
            return fires;
        }
        --budget;
        ++fires;
        Value old = std::move(w.shadow);
        w.shadow = now;
        const std::string name = w.name;
        const bool declared = w.declared;
        const std::vector<uint64_t> tokens = w.tokens;   // copy: a handler may unwatch
        if (declared)
        {
            // Private is fine: the runtime calls it on the class's own behalf.
            // A class without the function gets nothing (callFunction is silent).
            callFunction(owner, "OnChanged_" + name, /*requirePublic=*/false, { old });
            if (find(owner)) dispatchChanged(owner, name, now);
        }
        if (!tokens.empty() && onVariableChanged)
            onVariableChanged(owner, name, old, now, tokens);
    }
    return fires;
}

void Runtime::dispatchChanged(InstanceId owner, const std::string& name, const Value& now)
{
    if (m_dispatchDepth >= 32) return;   // same bound as dispatchToListeners
    const std::string evName = name + "Changed";
    const EventId ev = eventId(evName);
    auto oit = m_listeners.find(owner);
    if (oit == m_listeners.end()) return;
    auto eit = oit->second.find(ev);
    if (eit == oit->second.end()) return;

    const std::vector<InstanceId> listeners = eit->second;   // copy: a handler may re-bind
    ++m_dispatchDepth;
    for (InstanceId l : listeners)
    {
        if (l == owner) continue;            // its own change goes to OnChanged_, not here
        Inst* li = find(l);
        if (!li) continue;
        if (++m_dispatchFires > kMaxDispatchFires)
        {
            if (m_dispatchFires == kMaxDispatchFires + 1)
                hcError("event dispatch budget exceeded while dispatching '" + evName + "' - aborting it");
            break;
        }

        // The listener's handler signature, as for OnDestroyed.
        bool handles = false, wantsArg = false;
        PinType argType = PinType::Float;
        std::string argTypeName;
        if (li->compiled)
        {
            for (const CompiledEventInfo& e : li->compiled->eventInfos())
                if (e.name && evName == e.name && e.elem == 0)
                {
                    handles  = true;
                    wantsArg = e.argType >= 0;
                    argType  = (PinType)e.argType;
                    argTypeName = e.typeName ? e.typeName : "";
                }
        }
        else if (const int lv = levelHandlingEvent(*li, evName, 0); lv >= 0)
        {
            handles = true;
            for (const Node& n : li->levels[(size_t)lv].nodes)
                if (n.type == NodeType::Event && n.s == evName && n.elem == 0)
                {
                    wantsArg = n.hasArg;
                    argType  = n.propType;
                    argTypeName = n.typeName;
                    break;
                }
        }
        if (!handles) continue;

        Value arg;   // no argument: "it changed" is the message
        if (wantsArg)
        {
            // Checked, not coerced, as for OnDestroyed: a Float handler on an
            // Int variable takes it (the pull's numeric rule), a String one
            // on a struct does not.
            std::string detail;
            if (!pullShapesCompatible(now.type, now.kind(), now.keyType, now.typeName,
                                      argType, ContainerKind::None, PinType::String, argTypeName,
                                      &detail))
            {
                const std::string lKey = li->cls.key.empty() ? std::string("<graph>") : li->cls.key;
                if (m_extractWarned.insert("changed|" + lKey + "|" + evName).second)
                    hcWarn("Notify on Change: '" + lKey + "' handles '" + evName +
                           "' with an argument that does not fit (" + detail + "); handler skipped");
                continue;
            }
            Value shape;
            shape.type = argType;
            shape.typeName = argTypeName;
            arg = pullConvert(now, shape);
        }
        if (li->compiled) li->compiled->fireEvent(evName, 0, arg);
        else              runEventOnLevel(*li, l, evName, 0, arg);
    }
    --m_dispatchDepth;
    if (m_dispatchDepth == 0) m_dispatchFires = 0;
}

bool Runtime::instanceIsA(InstanceId id, const std::string& classKey) const
{
    const Inst* inst = find(id);
    if (!inst || classKey.empty()) return false;
    // The exact class, then the HorizonCode ancestry, then the engine
    // taxonomy. The middle one is what makes `Cast To Enemy` succeed on a
    // Goblin — and it is a plain list rather than a walk because resolving it
    // needs the content system, which this layer deliberately cannot reach.
    if (!inst->cls.key.empty() && inst->cls.key == classKey) return true;
    for (const std::string& ancestor : inst->cls.chain)
        if (ancestor == classKey) return true;
    return engineClassIsA(inst->cls.baseClass, classKey);
}

const std::string& Runtime::classKeyOf(InstanceId id) const
{
    static const std::string kNone;
    const Inst* inst = find(id);
    return inst ? inst->cls.key : kNone;
}

const std::string& Runtime::baseClassOf(InstanceId id) const
{
    static const std::string kNone;
    const Inst* inst = find(id);
    return inst ? inst->cls.baseClass : kNone;
}

CompiledInstance* Runtime::compiledOf(InstanceId id) const
{
    const Inst* inst = find(id);
    return inst ? inst->compiled.get() : nullptr;
}

void Runtime::setOwnedEntity(InstanceId id, uint32_t entity)
{
    if (Inst* inst = find(id)) inst->ownedEntity = entity;
}

uint32_t Runtime::ownedEntity(InstanceId id) const
{
    const Inst* inst = find(id);
    return inst ? inst->ownedEntity : 0u;
}

void Runtime::remove(InstanceId id)
{
    // The instance disappears LOGICALLY here (find() hides doomed ids, so no
    // event/call/alive reaches it any more), but the Inst itself — its graphs
    // and, for compiled classes, the object whose member function may be on
    // the stack RIGHT NOW — must outlive the current run: "Destroy Widget
    // (Get Self)" reaches this mid-execution, and runExecChain keeps reading
    // the graph after the node returns. purgeDoomed() frees it once nothing
    // can be executing (top of update(), clear, level GC).
    m_doomed.insert(id);
    m_listeners.erase(id);                       // dispatchers this instance owned
    for (auto& [owner, events] : m_listeners)    // its subscriptions to others
        for (auto& [ev, vec] : events)
            vec.erase(std::remove(vec.begin(), vec.end(), id), vec.end());
    // Its scheduled Delay continuations die with it (never resume a ghost).
    m_pending.erase(std::remove_if(m_pending.begin(), m_pending.end(),
        [&](const PendingResume& p){ return p.id == id; }), m_pending.end());
    // So does a run of its that is stopped at a breakpoint.
    m_suspended.erase(std::remove_if(m_suspended.begin(), m_suspended.end(),
        [&](const SuspendedRun& r){ return r.instance == id; }), m_suspended.end());
    // Its bindings go (Bind To §3.1). Bindings whose SOURCE it was notice that
    // themselves at their next compare and rest.
    m_bindings.erase(std::remove_if(m_bindings.begin(), m_bindings.end(),
        [&](const Binding& b){ return b.owner == id; }), m_bindings.end());
    // Its watches too, script subscriptions included: nothing reports a ghost.
    m_watched.erase(std::remove_if(m_watched.begin(), m_watched.end(),
        [&](const Watched& w){ return w.owner == id; }), m_watched.end());
    if (id == m_gameInstance) { m_gameInstance = 0; m_gameInstanceCompiled = nullptr; }
}
void Runtime::destroy(InstanceId id)
{
    // Symmetric teardown counterpart to Create Object / widget create (which fire
    // "Construct"): let the instance run its destructor before it's unregistered.
    if (!find(id)) return;
    // Guard re-entrancy: a Destruct handler that destroys this same instance
    // (e.g. Destroy Widget on Get Self) would otherwise re-fire Destruct forever.
    if (!m_destructing.insert(id).second) return;
    fireDestruct(id);
    // Extract on Destruct (design §3.4): AFTER the instance's own Destruct, so
    // the values it set last are the ones that go out, and BEFORE remove, so
    // every variable is still readable and a listener can still Get (Ref)
    // through the @Self it was handed. Destruct may have unregistered the
    // instance itself (a host reacting to it); then there is nothing to read.
    if (find(id))
    {
        const Value payload = buildExtract(id);
        dispatchDestroyed(id, payload);
    }
    remove(id);
    m_destructing.erase(id);
}

// ── Extract on Destruct (design §3.4) ───────────────────────────────────────
Value Runtime::buildExtract(InstanceId id)
{
    Inst* inst = find(id);
    if (!inst) return {};
    const std::string clsKey = inst->cls.key.empty() ? std::string("<graph>") : inst->cls.key;

    if (inst->compiled)
    {
        Value out;
        return inst->compiled->extractOnDestruct(out) ? out : Value{};
    }

    // The leaf-most level that names a struct decides, WHOLE: a derived class
    // with its own spec replaces the base's, one without inherits it.
    const ExtractSpec* spec = nullptr;
    for (size_t lv = inst->levels.size(); lv-- > 0 && !spec; )
        if (!inst->levels[lv].extract.empty()) spec = &inst->levels[lv].extract;
    if (!spec) return {};

    HE::StructDef def;
    if (!HE::TypeRegistry::instance().getStruct(spec->structPath, def))
    {
        if (m_extractWarned.insert(clsKey + "|struct").second)
            hcWarn("Extract on Destruct: '" + clsKey + "' - struct '" + spec->structPath +
                   "' is not registered; OnDestroyed goes out without data");
        return {};
    }
    Value out = HE::TypeRegistry::instance().makeDefaultValue(spec->structPath);
    if (out.type != PinType::Struct) return {};

    // A copy of the spec: getVariable below cannot add or drop instances, but
    // nothing here should hold a pointer into an Inst across calls into it.
    const ExtractSpec s = *spec;
    for (const ExtractMapEntry& m : s.map)
    {
        ExtractFailure why = ExtractFailure::None;
        std::string detail;
        const HE::StructField* f = def.findField(m.member);
        const size_t idx = f ? (size_t)(f - def.fields.data()) : out.items.size();
        if (!f || idx >= out.items.size())
            why = ExtractFailure::NoSuchMember;
        else if (m.var == kExtractSelf)
        {
            const Value& shape = out.items[idx];
            if (shape.type != PinType::Ref || shape.kind() != ContainerKind::None)
                why = ExtractFailure::SelfNotRef;
            else
                out.items[idx] = Value::ofRef(id);
        }
        else
        {
            // Declared? getVariable would answer an undeclared name with an
            // empty value, and a deleted variable must say so, not send 0.
            // Any INSTANCE variable — private and inherited ones too, the class
            // is handing out its own data — but never a function-local.
            const Inst* i = find(id);
            const Variable* decl = i ? findVarInLevels(i->levels, m.var) : nullptr;
            if (!decl || decl->scope != 0)
                why = ExtractFailure::NoSuchVariable;
            else
            {
                const Value val = getVariable(id, m.var);
                const Value& shape = out.items[idx];
                if (!pullValuesCompatible(val, shape))
                {
                    why = ExtractFailure::TypeMismatch;
                    pullShapesCompatible(val.type, val.kind(), val.keyType, val.typeName,
                                         shape.type, shape.kind(), shape.keyType, shape.typeName,
                                         &detail);
                }
                else
                    out.items[idx] = pullConvert(val, shape);
            }
        }
        if (why != ExtractFailure::None)
        {
            // The member keeps the struct default. Once per (class, member).
            if (m_extractWarned.insert(clsKey + "|m|" + m.member).second)
                hcWarn("Extract on Destruct: '" + clsKey + "' - " +
                       extractFailureText(why, m.member, m.var, detail) +
                       "; struct default used");
        }
    }
    return out;
}

void Runtime::dispatchDestroyed(InstanceId owner, const Value& payload)
{
    if (m_dispatchDepth >= 32) return;   // same bound as dispatchToListeners
    static const EventId ev = eventId(kOnDestroyed);
    auto oit = m_listeners.find(owner);
    if (oit == m_listeners.end()) return;
    auto eit = oit->second.find(ev);
    if (eit == oit->second.end()) return;

    const std::vector<InstanceId> listeners = eit->second;   // copy: a handler may re-bind
    const bool hasPayload = payload.type == PinType::Struct && !payload.isArray;
    ++m_dispatchDepth;
    for (InstanceId l : listeners)
    {
        if (l == owner) continue;            // never the dying instance itself
        Inst* li = find(l);
        if (!li) continue;
        if (++m_dispatchFires > kMaxDispatchFires)
        {
            if (m_dispatchFires == kMaxDispatchFires + 1)
                hcError("event dispatch budget exceeded while dispatching 'OnDestroyed' — "
                        "destroy cascade? aborting it");
            break;
        }

        // The listener's handler signature: interpreted from the Event node
        // that answers, compiled from its event table.
        bool handles = false, wantsArg = false;
        PinType argType = PinType::Float;
        std::string argTypeName;
        if (li->compiled)
        {
            for (const CompiledEventInfo& e : li->compiled->eventInfos())
                if (e.name && kOnDestroyed == std::string(e.name))
                {
                    handles  = true;
                    wantsArg = e.argType >= 0;
                    argType  = (PinType)e.argType;
                    argTypeName = e.typeName ? e.typeName : "";
                }
        }
        else if (const int lv = levelHandlingEvent(*li, kOnDestroyed, 0); lv >= 0)
        {
            handles = true;
            for (const Node& n : li->levels[(size_t)lv].nodes)
                if (n.type == NodeType::Event && n.s == kOnDestroyed && n.elem == 0)
                {
                    wantsArg = n.hasArg;
                    argType  = n.propType;
                    argTypeName = n.typeName;
                    break;
                }
        }
        if (!handles) continue;

        Value arg;   // no argument: the payload is dropped, "it died" is the message
        if (wantsArg)
        {
            const bool fits = hasPayload && argType == PinType::Struct &&
                              (argTypeName.empty() || argTypeName == payload.typeName);
            if (!fits)
            {
                // A foreign struct coerced would be nonsense values; a missing
                // one would be a default nobody sent. Skip, say it once.
                const std::string lKey = li->cls.key.empty() ? std::string("<graph>") : li->cls.key;
                const Inst* oi = find(owner);
                const std::string oKey = oi && !oi->cls.key.empty() ? oi->cls.key : std::string("<graph>");
                const std::string sent = hasPayload ? payload.typeName : std::string("no data");
                if (m_extractWarned.insert(lKey + "|l|" + sent + "|" + argTypeName).second)
                    hcWarn("OnDestroyed: '" + lKey + "' expects " +
                           (argTypeName.empty() ? std::string("a struct") : "'" + argTypeName + "'") +
                           " but '" + oKey + "' sends " +
                           (hasPayload ? "'" + payload.typeName + "'" : std::string("no data (no Extract on Destruct)")) +
                           "; handler skipped");
                continue;
            }
            arg = payload;
        }
        if (li->compiled) li->compiled->fireEvent(kOnDestroyed, 0, arg);
        else              runEventOnLevel(*li, l, kOnDestroyed, 0, arg);
    }
    --m_dispatchDepth;
    if (m_dispatchDepth == 0) m_dispatchFires = 0;
}
bool Runtime::alive(InstanceId id) const { return find(id) != nullptr; }
void Runtime::clear()
{
    m_insts.clear();
    m_doomed.clear();
    m_listeners.clear();
    m_pending.clear();
    m_suspended.clear();
    m_bindings.clear();
    m_watched.clear();
    m_breakNext = false;
    m_gameInstance = 0;
    m_gameInstanceCompiled = nullptr;
}

// The GameInstance is keyed by the HOST, not by a file: it is the one class the
// codegen already names "__game_instance__", and the loose GameInstance.hcode it
// comes from is not a content asset with a path.
static const ClassIdentity kGameInstanceIdentity{ "__game_instance__", "Object" };

InstanceId Runtime::setGameInstance(Graph graph, HostBindings bindings)
{
    if (m_gameInstance) remove(m_gameInstance);
    // Without Pull on Construct (design §2.3): the Game Instance would be its
    // own source, and fireInit reseeds it anyway.
    std::vector<Graph> one;
    one.push_back(std::move(graph));
    m_gameInstance = registerLevels(std::move(one), std::move(bindings), kGameInstanceIdentity,
                                    /*pull=*/false);
    m_gameInstanceCompiled = nullptr;   // interpreted
    return m_gameInstance;
}

InstanceId Runtime::setGameInstanceCompiled(CompiledPtr inst, HostBindings bindings)
{
    if (!inst) return m_gameInstance; // don't drop a working GameInstance for a null one
    if (m_gameInstance) remove(m_gameInstance);
    m_gameInstance = registerCompiled(std::move(inst), std::move(bindings), kGameInstanceIdentity,
                                      /*pull=*/false);
    const Inst* gi = find(m_gameInstance);
    m_gameInstanceCompiled = gi ? gi->compiled.get() : nullptr;
    return m_gameInstance;
}

void Runtime::retainOnlyReachableFrom(InstanceId root)
{
    // Mark root + everything reachable through its Ref-typed variables.
    std::unordered_set<InstanceId> keep;
    std::vector<InstanceId>        stack;
    if (find(root)) { keep.insert(root); stack.push_back(root); }
    while (!stack.empty())
    {
        const InstanceId id = stack.back(); stack.pop_back();
        const Inst* i = find(id);
        if (!i) continue;
        // i->vars covers the interpreted store — and, for compiled instances,
        // the overflow store (undeclared names can hold Refs too).
        auto mark = [&](const HorizonCode::Value& v)
        {
            if (v.ref != 0 && !keep.count(v.ref) && find(v.ref))
            { keep.insert(v.ref); stack.push_back(v.ref); }
        };
        for (const auto& [name, val] : i->vars)
        {
            // A map's KEYS are typed separately from its values, so an object
            // held only as a key has to be marked through keyType — otherwise
            // the sweep frees it and the map keeps a key to nothing.
            if (val.keyType == PinType::Ref && val.kind() == HorizonCode::ContainerKind::Map)
                for (const auto& k : val.keys) mark(k);
            if (val.type != PinType::Ref) continue;
            mark(val);
            for (const auto& item : val.items) mark(item);   // Ref arrays / sets / map values
        }
        if (i->compiled)
        {
            std::vector<uint32_t> refs;
            i->compiled->collectRefs(refs);
            for (const uint32_t r : refs)
                if (r != 0 && !keep.count(r) && find(r))
                { keep.insert(r); stack.push_back(r); }
        }
    }
    // Sweep the unmarked (widgets + the level script are already gone by now, so
    // this only drops scene-scoped Create-Object instances the root doesn't hold).
    std::vector<InstanceId> doomed;
    for (const auto& [id, inst] : m_insts)
        if (!keep.count(id)) doomed.push_back(id);
    for (const InstanceId id : doomed) destroy(id); // fire "Destruct" before GC
    // Level GC runs from the (queued) level-switch request, never from inside a
    // runner — the deferred bodies can be freed for real right here.
    purgeDoomed();
}

const Graph& Runtime::graphOf(InstanceId id) const
{
    static const Graph kEmpty;
    const Inst* i = find(id);
    // The MOST DERIVED level — the class this instance is. Callers that want
    // the whole object's surface (which handlers it answers to) ask
    // eventBindingsOf, which unions the chain; this one is for inspecting the
    // class itself.
    return (i && i->hasGraph()) ? i->leaf() : kEmpty;
}

const Graph& Runtime::graphAt(InstanceId id, size_t level) const
{
    static const Graph kEmpty;
    const Inst* i = find(id);
    return (i && level < i->levels.size()) ? i->levels[level] : kEmpty;
}

Value Runtime::getVariable(InstanceId id, const std::string& name) const
{
    const Inst* i = find(id);
    if (!i) return {};
    if (i->compiled && findVarInfo(*i->compiled, name))
        return i->compiled->getVariable(name);
    auto it = i->vars.find(name);
    return it != i->vars.end() ? it->second : Value{};
}

void Runtime::setVariable(InstanceId id, const std::string& name, const Value& v)
{
    Inst* i = find(id);
    if (!i) return;
    // Compiled: declared members through reflection; unknown names fall through
    // to the overflow store — Set on an undeclared name still creates an entry.
    if (i->compiled && i->compiled->setVariable(name, v)) return;
    i->vars[name] = v;
}

bool Runtime::setPublicVariable(InstanceId id, const std::string& name, const Value& v)
{
    Inst* i = find(id);
    if (!i) return false;
    if (i->compiled)
    {
        const CompiledVarInfo* vi = findVarInfo(*i->compiled, name);
        if (!vi || vi->access != 0) return false;
        i->compiled->setVariable(name, v);
        return true;
    }
    const Variable* var = findVarInLevels(i->levels, name);
    if (!var || var->access != 0 || var->scope != 0) return false; // locals are never externally visible
    i->vars[name] = v;
    return true;
}

bool Runtime::isPublicVariable(InstanceId id, const std::string& name) const
{
    const Inst* i = find(id);
    if (!i) return false;
    if (i->compiled)
    {
        const CompiledVarInfo* vi = findVarInfo(*i->compiled, name);
        return vi && vi->access == 0;
    }
    const Variable* var = findVarInLevels(i->levels, name);
    return var && var->access == 0 && var->scope == 0;
}

bool Runtime::getPublicVariable(InstanceId id, const std::string& name, Value& out) const
{
    if (!isPublicVariable(id, name)) return false;
    out = getVariable(id, name);
    return true;
}

void Runtime::reseedVariables(InstanceId id)
{
    Inst* i = find(id);
    if (!i) return;
    i->vars.clear();
    i->nodeState.clear();   // DoOnce/FlipFlop start over with the fresh state
    if (i->compiled) { i->compiled->reseedVariables(); return; }
    // Root first, like addLevels: a derived declaration of the same name is the
    // one whose default survives.
    for (const Graph& g : i->levels)
        for (const auto& var : g.variables)
            if (var.scope == 0) i->vars[var.name] = variableDefaultValue(var);
}

const std::unordered_map<std::string, Value>& Runtime::variablesOf(InstanceId id) const
{
    static const std::unordered_map<std::string, Value> kEmpty;
    const Inst* i = find(id);
    return i ? i->vars : kEmpty;
}

std::unordered_map<std::string, Value> Runtime::variablesSnapshot(InstanceId id) const
{
    const Inst* i = find(id);
    if (!i) return {};
    std::unordered_map<std::string, Value> out = i->vars; // full store / overflow
    if (i->compiled)
        for (const auto& vi : i->compiled->varInfos())
            out[vi.name] = i->compiled->getVariable(vi.name);
    return out;
}

std::vector<Runtime::ReplicatedVar> Runtime::replicatedVariablesOf(InstanceId id) const
{
    std::vector<ReplicatedVar> out;
    const Inst* i = find(id);
    if (!i) return out;

    // A name declared at two levels is ONE property, and the leaf's declaration
    // is the one that counts — the same "leaf-most wins" rule eventBindingsOf
    // applies to events. The scan runs root-first (wire order) and a later
    // level REPLACES an earlier entry in place, so the index a base class's
    // variable occupies does not move when a derived class re-declares it.
    auto report = [&out](const std::string& name, PinType type, bool notify)
    {
        for (ReplicatedVar& v : out)
            if (v.name == name) { v.type = type; v.notify = notify; return; }
        out.push_back({ name, type, notify });
    };

    if (i->compiled)
    {
        for (const auto& vi : i->compiled->varInfos())
            if (vi.replicated && vi.type != PinType::Ref)
                report(vi.name, vi.type, vi.repNotify);
        return out;
    }
    for (const Graph& g : i->levels)
        for (const Variable& v : g.variables)
            if (v.replicated && v.scope == 0 && v.type != PinType::Ref)
                report(v.name, v.type, v.repNotify);
    return out;
}

std::vector<std::string> Runtime::savedVariablesOf(InstanceId id) const
{
    std::vector<std::string> out;
    const Inst* i = find(id);
    if (!i) return out;
    // Leaf-most declaration wins, as in replicatedVariablesOf: a derived class
    // that re-declares a variable without the box takes it OUT of the save.
    std::vector<std::pair<std::string, bool>> seen;
    auto report = [&seen](const std::string& name, bool saved)
    {
        for (auto& s : seen)
            if (s.first == name) { s.second = saved; return; }
        seen.emplace_back(name, saved);
    };
    if (i->compiled)
    {
        for (const auto& vi : i->compiled->varInfos())
            report(vi.name, vi.saveGame && isSaveableType(vi.type));
    }
    else
    {
        for (const Graph& g : i->levels)
            for (const Variable& v : g.variables)
                if (v.scope == 0) report(v.name, v.saveGame && isSaveableType(v.type));
    }
    for (auto& s : seen)
        if (s.second) out.push_back(std::move(s.first));
    return out;
}

Runtime::FunctionSignature Runtime::functionSignatureOf(InstanceId id,
                                                        const std::string& fn) const
{
    FunctionSignature sig;
    const Inst* i = find(id);
    if (!i) return sig;

    if (i->compiled)
    {
        // LAST match wins, not the first: the generated table lists a base
        // class's functions before the class's own, so a re-declared function's
        // Run On has to be read off the leaf — the same "leaf-most wins" rule
        // the interpreted branch below applies by scanning levels backwards.
        for (const auto& fi : i->compiled->funcInfos())
        {
            if (!fi.name || fn != fi.name) continue;
            sig = FunctionSignature{};
            sig.found     = true;
            sig.runOn     = fi.runOn;
            sig.anyClient = fi.anyClient;
            // A null table is "this codegen emitted no parameter types", which
            // is NOT the same as a function of no arguments — see the header.
            sig.hasParams = fi.params != nullptr;
            for (std::size_t k = 0; fi.params && k < fi.paramCount; ++k)
            {
                sig.params.push_back(fi.params[k]);
                sig.paramIsArray.push_back(fi.paramIsArray && fi.paramIsArray[k]);
            }
        }
        return sig;
    }

    // Leaf-first: the derived class's declaration is the one that counts, the
    // same rule levelWithFunction and levelHandlingEvent follow — the index's
    // first entry is the one that scan met first.
    const DispatchIndex& d = dispatchOf(*i);
    const auto it = d.functions.find(fn);
    if (it == d.functions.end()) return sig;
    const Node& n = *it->second.front().entry;
    sig.found     = true;
    sig.runOn     = n.runOn;
    sig.anyClient = n.anyClient;
    sig.hasParams = true;
    for (const FuncParam& p : n.params)
    {
        sig.params.push_back(p.type);
        sig.paramIsArray.push_back(p.isArray);
    }
    return sig;
}

std::vector<Runtime::EventBinding> Runtime::eventBindingsOf(InstanceId id) const
{
    std::vector<EventBinding> out;
    const Inst* i = find(id);
    if (!i) return out;
    if (i->compiled)
    {
        for (const auto& e : i->compiled->eventInfos())
            out.push_back({ e.name, e.elem });
        return out;
    }
    // Every level's handlers: a base class's Event is just as firable on this
    // instance as the derived class's own. A name declared on both appears once,
    // because the derived one replaced it (leaf-most wins) — searched leaf first
    // so that is the entry reported.
    for (auto lv = i->levels.rbegin(); lv != i->levels.rend(); ++lv)
        for (const auto& n : lv->nodes)
        {
            auto report = [&](const std::string& name, int elem)
            {
                const bool have = std::any_of(out.begin(), out.end(),
                    [&](const EventBinding& b) { return b.name == name && b.elem == elem; });
                if (!have) out.push_back({ name, elem });
            };
            // An Input Action node handles one event per exec-out, so it reports
            // all of them: this list is what says an instance cares about an
            // event at all, and a handler nobody knows about is never fired.
            if (n.type == NodeType::InputAction)
            {
                for (const std::string& ev : inputActionEventNames(n)) report(ev, 0);
                continue;
            }
            if (n.type != NodeType::Event) continue;
            report(n.s, n.elem);
        }
    return out;
}

// The Context binds variable access to the instance's private store and
// property/show/hide to its host. Captures (this, id) and looks the instance up
// on each call, so it tolerates concurrent add()/remove() of other instances.
std::string Runtime::classKeyAtLevel(InstanceId id, size_t level) const
{
    const Inst* i = find(id);
    if (!i) return {};
    // Compiled instances have no levels; their one class is the whole answer.
    if (!i->hasGraph()) return level == 0 ? i->cls.key : std::string{};
    const size_t n = i->levels.size();
    if (level >= n) return {};
    if (level == n - 1) return i->cls.key;
    // Levels are ROOT FIRST, the chain NEAREST FIRST and without the class
    // itself: level n-2 is chain[0], level 0 is chain[n-2]. The chain can be
    // shorter than that when resolveClass stopped on a cycle, hence the check.
    const size_t fromLeaf = n - 2 - level;
    return fromLeaf < i->cls.chain.size() ? i->cls.chain[fromLeaf] : std::string{};
}

Context Runtime::makeContext(InstanceId id, size_t level)
{
    Context ctx;
    // Who this graph is, for the trace (see Context::traceInstance). The
    // listener pointer is handed out even while no listener is set: a Context
    // outlives setExecListener for compiled instances, and the Runner checks
    // the function for emptiness at call time anyway.
    ctx.traceInstance = id;
    ctx.traceKey      = classKeyAtLevel(id, level);
    ctx.traceLevel    = level;
    ctx.onExecNode    = &m_execListener;
    // Breakpoints: the wrapped predicate and the landing spot, both members
    // (pointers, like the listener). Bound on first use rather than in the
    // constructor so a Runtime that never builds a Context never pays for it.
    if (!m_breakAt) bindDebugHooks();
    ctx.breakAt   = &m_breakAt;
    ctx.onSuspend = &m_onSuspend;
    ctx.getVariable = [this, id](const std::string& var) -> Value
    { return getVariable(id, var); };
    ctx.setVariable = [this, id](const std::string& var, const Value& v)
    { setVariable(id, var, v); };
    ctx.getProperty = [this, id](int elem, const std::string& prop) -> Value
    {
        const Inst* i = find(id);
        return (i && i->host.getProperty) ? i->host.getProperty(id, elem, prop) : Value{};
    };
    ctx.setProperty = [this, id](int elem, const std::string& prop, const Value& v)
    {
        const Inst* i = find(id);
        if (i && i->host.setProperty) i->host.setProperty(id, elem, prop, v);
    };
    // Through a reference: the bindings of the TARGET answer, not this
    // instance's. That is what makes the node work across widgets — a page's
    // graph reaching into a component it embeds, or a shared function reaching
    // into whatever it was handed.
    // An unwired Target means THIS instance. The same courtesy the engine
    // rows do for their own Target pins, and the reason these nodes are usable
    // straight out of the menu: reaching an element of one's own widget is the
    // common case, and it should not need a Get Self wired into it to work.
    // Zero is the sentinel; a real reference always goes where it points.
    ctx.getPropertyOn = [this, id](uint32_t target, const std::string& elem,
                                   const std::string& prop) -> Value
    {
        const uint32_t t = target ? target : id;
        const Inst* i = find(t);
        if (!i) { hcError("null reference — Get Property '" + prop + "' on a null/destroyed widget"); return {}; }
        return i->host.getPropertyOn ? i->host.getPropertyOn(t, elem, prop) : Value{};
    };
    ctx.setPropertyOn = [this, id](uint32_t target, const std::string& elem,
                                   const std::string& prop, const Value& v)
    {
        const uint32_t t = target ? target : id;
        const Inst* i = find(t);
        if (!i) { hcError("null reference — Set Property '" + prop + "' on a null/destroyed widget"); return; }
        if (i->host.setPropertyOn) i->host.setPropertyOn(t, elem, prop, v);
    };
    ctx.showSelf = [this, id]
    {
        const Inst* i = find(id);
        if (i && i->host.showSelf) i->host.showSelf(id);
    };
    ctx.hideSelf = [this, id]
    {
        const Inst* i = find(id);
        if (i && i->host.hideSelf) i->host.hideSelf(id);
    };
    // Reference-based delegation.
    ctx.emitEvent = [this, id](const std::string& event, const Value& arg)
    { emitEvent(id, event, arg); };
    ctx.emitEventId = [this, id](EventId ev, const Value& arg)
    { dispatchToListeners(id, ev, eventName(ev), arg); };
    ctx.bindEventId = [this, id](uint32_t target, EventId ev)
    {
        if (!find(target)) { hcError("null reference — Bind Event '" + eventName(ev) +
                                     "' on a null/destroyed object"); return; }
        if (!find(id)) return;
        auto& vec = m_listeners[target][ev];
        if (std::find(vec.begin(), vec.end(), id) == vec.end()) vec.push_back(id);
    };
    ctx.bindEvent = [this, id](uint32_t target, const std::string& event)
    {
        if (!find(target)) { hcError("null reference — Bind Event '" + event + "' on a null/destroyed object"); return; }
        bindEvent(target, event, id);
    };
    ctx.callExternal = [this](uint32_t target, const std::string& fn,
                              const std::vector<Value>& args) -> std::vector<Value>
    {
        if (!find(target)) { hcError("null reference — Call Function '" + fn + "' on a null/destroyed object"); return {}; }
        std::vector<Value> out;
        if (!callFunction(target, fn, /*requirePublic=*/true, args, &out))
            hcWarn("function '" + fn + "' not found or not public on the target object");
        return out;
    };
    // Read/write a variable on another instance — only if it's declared public.
    ctx.getExternal = [this](uint32_t target, const std::string& var) -> Value
    {
        // An element reference: `var` is one of the element's properties, read
        // through its widget's own binding — the same one Get Property uses.
        if (isElementRef(target))
        {
            const ElementSlot* s = elementSlot(target);
            if (!s) { hcError("null reference — Get '" + var + "' on a destroyed widget's element"); return {}; }
            const Inst* o = find(s->owner);
            return o->host.getProperty ? o->host.getProperty(s->owner, s->elem, var) : Value{};
        }
        const Inst* i = find(target);
        if (!i) { hcError("null reference — Get '" + var + "' on a null/destroyed object"); return {}; }
        if (i->compiled)
        {
            const CompiledVarInfo* vi = findVarInfo(*i->compiled, var);
            if (!vi || vi->access != 0)
            { hcWarn("variable '" + var + "' not found or not public on the target object"); return {}; }
            return i->compiled->getVariable(var);
        }
        const Variable* v = findVarInLevels(i->levels, var);
        if (!v || v->access != 0 || v->scope != 0) // locals are never externally visible
        { hcWarn("variable '" + var + "' not found or not public on the target object"); return {}; }
        auto it = i->vars.find(var);
        return it != i->vars.end() ? it->second : Value{};
    };
    ctx.setExternal = [this](uint32_t target, const std::string& var, const Value& val)
    {
        if (isElementRef(target))
        {
            const ElementSlot* s = elementSlot(target);
            if (!s) { hcError("null reference — Set '" + var + "' on a destroyed widget's element"); return; }
            const Inst* o = find(s->owner);
            if (o->host.setProperty) o->host.setProperty(s->owner, s->elem, var, val);
            return;
        }
        if (!find(target)) { hcError("null reference — Set '" + var + "' on a null/destroyed object"); return; }
        if (!setPublicVariable(target, var, val))
            hcWarn("variable '" + var + "' not found or not public on the target object");
    };
    // Compiled-to-compiled shortcut: hand the object over so generated code can
    // call it directly. Interpreted instances answer null, which is exactly what
    // makes the generated fast path fall back to the seam below.
    ctx.resolveCompiled = [this](uint32_t target) -> CompiledInstance*
    {
        const Inst* i = find(target);
        return i ? i->compiled.get() : nullptr;
    };
    ctx.getSelf = [id] { return Value::ofRef(id); };
    ctx.getElementRef = [this, id](int elem) { return Value::ofRef(elementRef(id, elem)); };
    // Looked up at call time: a compiled instance binds its Context once.
    ctx.elementHandle = [this, id](int elem) -> int
    {
        const Inst* i = find(id);
        return i && i->host.elementHandle ? i->host.elementHandle(id, elem) : 0;
    };
    ctx.getGameInstance = [this] { return Value::ofRef(m_gameInstance); };
    // No lookup for the one reference whose class is fixed at generation time.
    ctx.gameInstanceCompiled = [this] { return m_gameInstanceCompiled; };
    // World-level services (shared by every instance) — forwarded through the
    // runtime at CALL time, never copied. A copy would freeze whatever was
    // bound at context creation: interpreted instances rebuild their Context
    // every fire so they never noticed, but a COMPILED instance binds its
    // Context once at addCompiled — registering it before setServices (the
    // GameInstance boot order) would leave it with dead services forever.
    //
    // The three that can REGISTER an instance (createWidget, createObject, and
    // callApi, whose rows may spawn) say who is asking while they run: the
    // registration they lead to reads its creator off m_creatorStack (Pull on
    // Construct's "Creator" source, design §2.3). The calls are synchronous to
    // the registration, so nothing has to travel through Services for it.
    ctx.createWidget  = [this, id](const std::string& path, const SpawnValues& spawn) -> int
    {
        if (!m_services.createWidget) return 0;
        CreatorScope creating(m_creatorStack, id);
        return m_services.createWidget(path, spawn);
    };
    ctx.showWidget    = [this](int id_) { if (m_services.showWidget) m_services.showWidget(id_); };
    ctx.hideWidget    = [this](int id_) { if (m_services.hideWidget) m_services.hideWidget(id_); };
    ctx.destroyWidget = [this](int id_) { if (m_services.destroyWidget) m_services.destroyWidget(id_); };
    // Straight passthrough, including the nullptr-means-"as authored" pointers:
    // the call is synchronous, so the caller's vec3 locals outlive it and there
    // is nothing here to own or copy.
    ctx.createObject  = [this, id](const std::string& path, const float* pos,
                                   const float* rot) -> uint32_t
    {
        if (!m_services.createObject) return 0u;
        CreatorScope creating(m_creatorStack, id);
        return m_services.createObject(path, pos, rot);
    };
    ctx.destroyObject = [this](uint32_t ref) { if (m_services.destroyObject) m_services.destroyObject(ref); };
    ctx.callApi       = [this, id](const std::string& apiId, const std::vector<Value>& args) -> std::vector<Value>
    {
        if (!m_services.callApi) return {};
        CreatorScope creating(m_creatorStack, id);
        return m_services.callApi(id, apiId, args);
    };
    // No CreatorScope here: the Ctx is handed out, the calls come later, and
    // Engine::Scripting::HorizonCode::Scope pushes the creator for as long as they run.
    ctx.apiCtx        = [this, id](HE::impl::Ctx& out) -> bool
    {
        if (!m_services.apiCtx) return false;
        m_services.apiCtx(id, out);
        return true;
    };
    // Multiplayer: the Call Function node asks this before running anything
    // whose entry has Run On set (plan §7.2). Unbound = false = run it here,
    // which is what every runtime without a session answers.
    ctx.rpcRoute      = [this, id](const std::string& fn, const std::vector<Value>& args,
                                   std::uint8_t runOn, bool anyClient) -> bool
    { return m_rpcRoute ? m_rpcRoute(id, fn, args, runOn, anyClient) : false; };
    // Latent flow + liveness + per-node state (all runtime-side).
    ctx.scheduleResume = [this, id, level](int nodeId, float seconds, bool realTime)
    {
        if (!find(id)) return;
        // Retriggering a pending Delay is ignored (Unreal semantics) — the
        // running timer wins; a tick-driven Delay can't stack continuations.
        // Compared per LEVEL too: the same node id in a base and a derived
        // graph are two different Delays.
        for (const auto& p : m_pending)
            if (p.id == id && p.level == level && p.node == nodeId) return;
        m_pending.push_back({ id, level, nodeId, seconds > 0.0f ? seconds : 0.0f, realTime });
    };
    // An inherited call: resolved across the instance's OTHER levels, and only
    // to public members — a base class's private function stays its own.
    ctx.callOwn = [this, id](const std::string& fn, const std::vector<Value>& args,
                             std::vector<Value>* results) -> bool
    {
        Inst* i = find(id);
        if (!i) return false;
        const int lv = levelWithFunction(*i, fn, /*publicOnly=*/true);
        if (lv < 0)
        {
            // The Runner only gets here for a name its OWN graph lacks, so this
            // is a Call Function node naming a function that no level of the
            // class has (renamed or deleted since the node was placed) — or a
            // base's private one. Silently skipping it made the call look like
            // a function that does nothing; the node is current, so the console
            // row leads back to it.
            hcError("Call Function '" + fn + "' — no such function in this class or "
                    "its base classes (or it is private to a base); call skipped");
            return false;
        }
        // An INHERITED function carries its Run On exactly like a local one
        // (plan §7.2): the mode lives on the entry node, and which graph that
        // node happens to sit in is not the caller's business. Without this,
        // moving a Server function up into a base class would quietly turn it
        // back into a local call on whichever machine ran the caller.
        // The level's FIRST entry of that name, whatever its access — the
        // index keeps node order within a level, so this is the one a scan of
        // the level would have met first.
        for (const DispatchIndex::Function& f : dispatchOf(*i).functions.at(fn))
        {
            if (f.level != (size_t)lv) continue;
            const Node& fe = *f.entry;
            if (fe.runOn != (std::uint8_t)RunOn::Local && m_rpcRoute &&
                m_rpcRoute(id, fn, args, fe.runOn, fe.anyClient))
                return true;   // on the wire; nothing runs here, and no results
            break;
        }
        // Same cross-runner recursion guard as Runtime::callFunction — this is
        // the one call edge that builds its Runner without going through it.
        if (m_callDepth >= kMaxCallDepth)
        {
            hcError("call depth limit hit calling inherited '" + fn +
                    "' — recursive call chain aborted");
            return false;
        }
        ++m_callDepth;
        Runner r(i->levels[lv], contextFor(*i, id, (size_t)lv));
        const bool ok = r.callFunction(fn, /*requirePublic=*/false, args, results);
        --m_callDepth;
        return ok;
    };
    ctx.isValid = [this](uint32_t target)
    { return find(target) != nullptr || elementSlot(target) != nullptr || (target & kRemoteRefTag) != 0; };
    ctx.isA = [this](uint32_t target, const std::string& classKey)
    { return instanceIsA(target, classKey); };
    ctx.getNodeState = [this, id, level](int nodeId) -> Value
    {
        const Inst* i = find(id);
        if (!i || level >= i->nodeState.size()) return {};
        const auto& m = i->nodeState[level];
        auto it = m.find(nodeId);
        return it != m.end() ? it->second : Value{};
    };
    ctx.setNodeState = [this, id, level](int nodeId, const Value& v)
    {
        if (Inst* i = find(id)) i->stateAt(level)[nodeId] = v;
    };
    return ctx;
}

std::shared_ptr<const Context> Runtime::contextFor(Inst& i, InstanceId id, size_t level)
{
    // Built by a Runtime that has since been moved from: its lambdas hold the
    // old `this`. Never happens in the engine; costs one compare to rule out.
    if (i.contextsOf != this) { i.contexts.clear(); i.contextsOf = this; }
    if (i.contexts.size() <= level) i.contexts.resize(level + 1);
    std::shared_ptr<const Context>& c = i.contexts[level];
    if (!c) c = std::make_shared<const Context>(makeContext(id, level));
    return c;
}

// ── Breakpoints ──────────────────────────────────────────────────────────────
void Runtime::bindDebugHooks()
{
    m_breakAt = [this](uint32_t instance, const std::string& classKey, size_t level, int nodeId)
    {
        // Step and break-next stop at the next node no matter whose; the
        // predicate stops where the host put a breakpoint. Step is NOT
        // consumed here — it stays armed for the whole of debugStep, and a
        // run whose chain ends without another node simply finishes.
        if (m_stepping) return true;
        if (m_breakNext) { m_breakNext = false; return true; }
        return m_breakPredicate && m_breakPredicate(instance, classKey, level, nodeId);
    };
    m_onSuspend = [this](SuspendedRun&& run)
    {
        // A step's re-stop goes to the FRONT: it is the run the person is
        // walking, and Step acts on the first one. Everything else queues.
        const SuspendedSite site{ run.instance, run.classKey, run.level, run.nodeId };
        if (m_stepping) m_suspended.insert(m_suspended.begin(), std::move(run));
        else            m_suspended.push_back(std::move(run));
        if (m_suspendListener) m_suspendListener(site);
    };
}

std::vector<Runtime::SuspendedSite> Runtime::suspendedSites() const
{
    std::vector<SuspendedSite> out;
    out.reserve(m_suspended.size());
    for (const SuspendedRun& r : m_suspended)
        out.push_back({ r.instance, r.classKey, r.level, r.nodeId });
    return out;
}

const SuspendedRun* Runtime::suspendedRun(size_t index) const
{
    return index < m_suspended.size() ? &m_suspended[index] : nullptr;
}

void Runtime::resumeRun(SuspendedRun run)
{
    Inst* i = find(run.instance);
    if (!i || i->compiled) return;              // gone, or never ours to stop
    if (run.level >= i->levels.size()) return;  // that level is gone
    // Same shape as an expired Delay: a fresh Runner on the graph the run
    // stopped in, with a fresh Context — the captured state is the run's own.
    Runner runner(i->levels[run.level], contextFor(*i, run.instance, run.level));
    runner.resumeSuspended(std::move(run));
}

void Runtime::debugContinue()
{
    // Snapshot first: a resumed run may stop again (appending), destroy
    // instances (remove() prunes), or re-enter through a listener.
    std::vector<SuspendedRun> runs;
    runs.swap(m_suspended);
    for (SuspendedRun& r : runs) resumeRun(std::move(r));
}

void Runtime::debugStep()
{
    if (m_suspended.empty()) return;
    SuspendedRun run = std::move(m_suspended.front());
    m_suspended.erase(m_suspended.begin());
    m_stepping = true;
    resumeRun(std::move(run));
    m_stepping = false;
}

void Runtime::debugAbort()
{
    m_suspended.clear();
    m_breakNext = false;
}

void Runtime::update(float dt, float unscaledDt)
{
    // Nothing is executing between frames — free the bodies of instances that
    // destroyed themselves (or each other) mid-run since the last tick.
    purgeDoomed();
    if (m_pending.empty()) return;
    // A caller with no notion of a time scale passes one number and means it
    // for every Delay — the behaviour this had before Real Time existed.
    const float realDt = unscaledDt < 0.0f ? dt : unscaledDt;
    // Decrement first, then snapshot the expired set: a resumed chain may
    // schedule NEW delays (they must wait at least one tick), destroy
    // instances (remove() prunes m_pending), or re-enter update indirectly.
    std::vector<PendingResume> expired;
    for (auto& p : m_pending) p.remaining -= p.realTime ? realDt : dt;
    for (const auto& p : m_pending)
        if (p.remaining <= 0.0f) expired.push_back(p);
    m_pending.erase(std::remove_if(m_pending.begin(), m_pending.end(),
        [](const PendingResume& p){ return p.remaining <= 0.0f; }), m_pending.end());

    for (const auto& p : expired)
    {
        Inst* i = find(p.id);
        if (!i) continue;   // destroyed while waiting
        if (i->compiled)
            i->compiled->resumeFrom(p.node);
        else
        {
            // Resume in the graph the Delay was scheduled from. The node id
            // alone would not say which — a base and a derived graph each have
            // their own node 7, and resuming in the wrong one would run a
            // different chain than the one that paused.
            if (p.level >= i->levels.size()) continue;   // that level is gone
            Runner runner(i->levels[p.level], contextFor(*i, p.id, p.level));
            runner.resumeFrom(p.node);
        }
    }
}

// The host hears the event after the graph ran (HostBindings::onEvent: a
// widget's events for Lua and Python). Found again and its function copied: a
// handler may have created or destroyed instances, moving the one it ran on.
#define HE_HC_NOTIFY_HOST(id, name, elem, arg)                                  \
    if (Inst* h_ = find(id); h_ && h_->host.onEvent)                            \
    { const auto onEvent_ = h_->host.onEvent; onEvent_(id, name, elem, arg); }

// ── the engine's own events ─────────────────────────────────────────────────
// One shape, twenty-odd entry points. `hook` is the CompiledInstance method for
// events whose only payload is the element; the ones that carry a value spell
// their own dispatch out below, because their hook signatures differ.
//
// The listener pass is NOT optional for the events that report something that
// HAPPENED to the instance (a click, a value, a contact): fireEvent reaches
// everyone bound to this instance after the owner's own handlers (§3.5), and
// skipping it would break dispatcher patterns silently — nothing would report
// it. The LIFECYCLE events below are the one exception, see there.
// The element-only pointer/focus events.
#define HE_HC_POINTER_EVENT(fn, name, hookFn)                                   \
    void Runtime::fn(InstanceId id, int elem)                                   \
    {                                                                           \
        Inst* i = find(id);                                                     \
        if (!i) return;                                                         \
        if (i->compiled) i->compiled->hookFn(elem);                             \
        else runEventOnLevel(*i, id, name, elem, {}); \
        static const EventId ev = eventId(name);                                \
        dispatchToListeners(id, ev, name, {});                                  \
        HE_HC_NOTIFY_HOST(id, name, elem, Value{})                              \
    }
HE_HC_POINTER_EVENT(fireOnClicked,    "OnClicked",    onClicked)
HE_HC_POINTER_EVENT(fireOnPressed,    "OnPressed",    onPressed)
HE_HC_POINTER_EVENT(fireOnReleased,   "OnReleased",   onReleased)
HE_HC_POINTER_EVENT(fireOnHoverEnter, "OnHoverEnter", onHoverEnter)
HE_HC_POINTER_EVENT(fireOnHoverExit,  "OnHoverExit",  onHoverExit)
HE_HC_POINTER_EVENT(fireOnFocused,    "OnFocused",    onFocused)
HE_HC_POINTER_EVENT(fireOnUnfocused,  "OnUnfocused",  onUnfocused)
HE_HC_POINTER_EVENT(fireOnRightClicked, "OnRightClicked", onRightClicked)
HE_HC_POINTER_EVENT(fireOnDragStarted,  "OnDragStarted",  onDragStarted)
HE_HC_POINTER_EVENT(fireOnDragLeave,    "OnDragLeave",    onDragLeave)
#undef HE_HC_POINTER_EVENT

// The no-payload lifecycle events — their hooks take nothing, so they cannot
// share the element-carrying helper above.
//
// They run in the instance's OWN class only and are not passed to listeners
// (Thema 127, decision on design §9 question 3). The listener pass used to be
// here, and it never was a notification: dispatchToListeners runs the
// LISTENER's own event of the same name, so a class bound to another's
// "Destruct" ran its own teardown when the other died, with no payload and no
// word of who it was. "Another object died" is OnDestroyed now (destroy());
// the beginning of another's life has no listener event at all.
#define HE_HC_LIFECYCLE_EVENT(fn, name, hookFn)                                 \
    void Runtime::fn(InstanceId id)                                             \
    {                                                                           \
        Inst* i = find(id);                                                     \
        if (!i) return;                                                         \
        if (i->compiled) i->compiled->hookFn();                                 \
        else runEventOnLevel(*i, id, name, 0, {});                              \
        HE_HC_NOTIFY_HOST(id, name, 0, Value{})                                 \
    }
HE_HC_LIFECYCLE_EVENT(firePreConstruct,    "PreConstruct",    onPreConstruct)
HE_HC_LIFECYCLE_EVENT(fireConstruct,       "Construct",       onConstruct)
HE_HC_LIFECYCLE_EVENT(fireDestruct,        "Destruct",        onDestruct)
HE_HC_LIFECYCLE_EVENT(fireBeginPlay,       "BeginPlay",       onBeginPlay)
HE_HC_LIFECYCLE_EVENT(fireOnInit,          "OnInit",          onInit)
HE_HC_LIFECYCLE_EVENT(fireOnShutdown,      "OnShutdown",      onShutdown)
HE_HC_LIFECYCLE_EVENT(fireOnLevelLoaded,   "OnLevelLoaded",   onLevelLoaded)
HE_HC_LIFECYCLE_EVENT(fireOnLevelUnloaded, "OnLevelUnloaded", onLevelUnloaded)
#undef HE_HC_LIFECYCLE_EVENT

// A dialog closing is something that HAPPENED to the widget, not its
// lifecycle: an owner watching its popup is a legitimate listener.
#define HE_HC_PLAIN_EVENT(fn, name, hookFn)                                     \
    void Runtime::fn(InstanceId id)                                             \
    {                                                                           \
        Inst* i = find(id);                                                     \
        if (!i) return;                                                         \
        if (i->compiled) i->compiled->hookFn();                                 \
        else runEventOnLevel(*i, id, name, 0, {}); \
        static const EventId ev = eventId(name);                                \
        dispatchToListeners(id, ev, name, {});                                  \
        HE_HC_NOTIFY_HOST(id, name, 0, Value{})                                 \
    }
HE_HC_PLAIN_EVENT(fireOnDismissed,     "OnDismissed",     onDismissed)
#undef HE_HC_PLAIN_EVENT

// The value-carrying ones: same order, own signatures.
#define HE_HC_VALUE_EVENT(fn, name, argType, hookCall, boxed)                   \
    void Runtime::fn(InstanceId id, int elem, argType v)                        \
    {                                                                           \
        Inst* i = find(id);                                                     \
        if (!i) return;                                                         \
        if (i->compiled) i->compiled->hookCall;                                 \
        else runEventOnLevel(*i, id, name, elem, boxed); \
        static const EventId ev = eventId(name);                                \
        dispatchToListeners(id, ev, name, boxed);                               \
        HE_HC_NOTIFY_HOST(id, name, elem, boxed)                                \
    }
HE_HC_VALUE_EVENT(fireOnTextChanged,   "OnTextChanged",   const std::string&,
                  onTextChanged(elem, v),   Value::ofString(v))
HE_HC_VALUE_EVENT(fireOnTextCommitted, "OnTextCommitted", const std::string&,
                  onTextCommitted(elem, v), Value::ofString(v))
HE_HC_VALUE_EVENT(fireOnValueChanged,  "OnValueChanged",  float,
                  onValueChanged(elem, v),  Value::ofFloat(v))
HE_HC_VALUE_EVENT(fireOnCheckChanged,  "OnCheckChanged",  bool,
                  onCheckChanged(elem, v),  Value::ofBool(v))
HE_HC_VALUE_EVENT(fireOnSelectionChanged, "OnSelectionChanged", int,
                  onSelectionChanged(elem, v), Value::ofInt(v))
HE_HC_VALUE_EVENT(fireOnRowBind, "OnRowBind", int,
                  onRowBind(elem, v), Value::ofInt(v))

// The tween names its property as the designer does ("Text Color"); the event
// carries the engine enum UI.WidgetProperty (its entries are those names
// without the spaces), registered with the TypeRegistry by the engine API.
void Runtime::fireOnAnimationFinished(InstanceId id, int elem, const std::string& prop)
{
    Inst* i = find(id);
    if (!i) return;
    static constexpr const char* kKey = "engine:UI.WidgetProperty";
    std::string bare;
    for (char ch : prop) if (ch != ' ') bare += ch;
    int property = -1;
    HE::EnumDef def;
    if (HE::TypeRegistry::instance().getEnum(kKey, def))
        for (const auto& e : def.entries) if (e.name == bare) { property = e.value; break; }
    // Not a WidgetProperty (or the enum unregistered): nothing to name, and 0
    // would say RenderOpacity.
    if (property < 0)
    {
        hcWarn("OnAnimationFinished: \"" + prop + "\" is no UI.WidgetProperty - not fired");
        return;
    }
    Value p = Value::ofInt(property);
    p.type = PinType::Enum;
    p.typeName = kKey;
    const Value args = eventArgs({ p });
    if (i->compiled) i->compiled->onAnimationFinished(elem, property);
    else runEventOnLevel(*i, id, "OnAnimationFinished", elem, args);
    static const EventId ev = eventId("OnAnimationFinished");
    dispatchToListeners(id, ev, "OnAnimationFinished", args);
    HE_HC_NOTIFY_HOST(id, "OnAnimationFinished", elem, args)
}

// The clip event has no element: a clip belongs to the widget. It therefore
// cannot use the elem-carrying macro above, and spelling it out is shorter than
// a third macro for one event.
void Runtime::fireOnClipFinished(InstanceId id, const std::string& clip)
{
    Inst* i = find(id);
    if (!i) return;
    if (i->compiled) i->compiled->onClipFinished(clip);
    else runEventOnLevel(*i, id, "OnClipFinished", 0, Value::ofString(clip));
    static const EventId ev = eventId("OnClipFinished");
    dispatchToListeners(id, ev, "OnClipFinished", Value::ofString(clip));
    HE_HC_NOTIFY_HOST(id, "OnClipFinished", 0, Value::ofString(clip))
}
HE_HC_VALUE_EVENT(fireOnRowActivated, "OnRowActivated", int,
                  onRowActivated(elem, v), Value::ofInt(v))
HE_HC_VALUE_EVENT(fireOnHeaderClicked, "OnHeaderClicked", int,
                  onHeaderClicked(elem, v), Value::ofInt(v))
HE_HC_VALUE_EVENT(fireOnNodeToggled, "OnNodeToggled", int,
                  onNodeToggled(elem, v), Value::ofInt(v))
HE_HC_VALUE_EVENT(fireOnFileDropped, "OnFileDropped", const std::string&,
                  onFileDropped(elem, v), Value::ofString(v))
HE_HC_VALUE_EVENT(fireOnTrayItem, "OnTrayItem", const std::string&,
                  onTrayItem(elem, v), Value::ofString(v))
HE_HC_VALUE_EVENT(fireOnMenuItem, "OnMenuItem", const std::string&,
                  onMenuItem(elem, v), Value::ofString(v))
HE_HC_VALUE_EVENT(fireOnWindowClosed, "OnWindowClosed", int,
                  onWindowClosed(elem, v), eventArgs({ windowValue(v) }))
HE_HC_VALUE_EVENT(fireOnHttpResponse, "OnHttpResponse", int,
                  onHttpResponse(elem, v), Value::ofInt(v))
HE_HC_VALUE_EVENT(fireOnTimer, "OnTimer", int,
                  onTimer(elem, v), eventArgs({ timerValue(v) }))
HE_HC_VALUE_EVENT(fireOnFileChanged, "OnFileChanged", const std::string&,
                  onFileChanged(elem, v), Value::ofString(v))
HE_HC_VALUE_EVENT(fireOnLinkClicked, "OnLinkClicked", const std::string&,
                  onLinkClicked(elem, v), Value::ofString(v))
HE_HC_VALUE_EVENT(fireOnDateChanged, "OnDateChanged", const std::string&,
                  onDateChanged(elem, v), Value::ofString(v))
HE_HC_VALUE_EVENT(fireOnColorChanged, "OnColorChanged", const glm::vec4&,
                  onColorChanged(elem, v), Value::ofColor(v))
HE_HC_VALUE_EVENT(fireOnDragMoved, "OnDragMoved", const glm::vec2&,
                  onDragMoved(elem, v), Value::ofVec2(v))
HE_HC_VALUE_EVENT(fireOnDragEnded, "OnDragEnded", bool,
                  onDragEnded(elem, v), Value::ofBool(v))
HE_HC_VALUE_EVENT(fireOnDragEnter, "OnDragEnter", const std::string&,
                  onDragEnter(elem, v), Value::ofString(v))
HE_HC_VALUE_EVENT(fireOnDrop, "OnDrop", const std::string&,
                  onDrop(elem, v), Value::ofString(v))
#undef HE_HC_VALUE_EVENT

// The physics contacts: one Int argument (the other entity), no element. Same
// shape as fireTick rather than the value events, so they get their own macro
// instead of four near-identical hand-written copies.
#define HE_HC_ENTITY_EVENT(fn, name, hook)                                      \
    void Runtime::fn(InstanceId id, uint32_t other)                             \
    {                                                                           \
        Inst* i = find(id);                                                     \
        if (!i) return;                                                         \
        const Value arg = Value::ofInt((int)other);                             \
        if (i->compiled) i->compiled->hook((int)other);                         \
        else runEventOnLevel(*i, id, name, 0, arg); \
        static const EventId ev = eventId(name);                                \
        dispatchToListeners(id, ev, name, arg);                                 \
    }
HE_HC_ENTITY_EVENT(fireOnBeginOverlap, "OnBeginOverlap", onBeginOverlap)
HE_HC_ENTITY_EVENT(fireOnEndOverlap,   "OnEndOverlap",   onEndOverlap)
HE_HC_ENTITY_EVENT(fireOnCollisionExit, "OnCollisionExit", onCollisionExit)
#undef HE_HC_ENTITY_EVENT

void Runtime::fireOnCollisionEnter(InstanceId id, uint32_t other, const Value& contact)
{
    Inst* i = find(id);
    if (!i) return;
    const Value args = eventArgs({ Value::ofInt((int)other), contact });
    if (i->compiled) i->compiled->onCollisionEnter((int)other, contact);
    else runEventOnLevel(*i, id, "OnCollisionEnter", 0, args);
    static const EventId ev = eventId("OnCollisionEnter");
    dispatchToListeners(id, ev, "OnCollisionEnter", args);
}

#define HE_HC_WATER_EVENT(fn, name, hook)                                                     \
    void Runtime::fn(InstanceId id, uint32_t entity, float speed, const glm::vec3& position)  \
    {                                                                                         \
        Inst* i = find(id);                                                                   \
        if (!i) return;                                                                       \
        const Value args = eventArgs({ Value::ofInt((int)entity), Value::ofFloat(speed),      \
                                       Value::ofVec3(position) });                            \
        if (i->compiled) i->compiled->hook((int)entity, speed, position);                     \
        else runEventOnLevel(*i, id, name, 0, args);                                          \
        static const EventId ev = eventId(name);                                              \
        dispatchToListeners(id, ev, name, args);                                              \
    }
HE_HC_WATER_EVENT(fireOnEnterWater, "OnEnterWater", onEnterWater)
HE_HC_WATER_EVENT(fireOnLeaveWater, "OnLeaveWater", onLeaveWater)
#undef HE_HC_WATER_EVENT

void Runtime::fireOnJointBroken(InstanceId id, uint32_t a, uint32_t b)
{
    Inst* i = find(id);
    if (!i) return;
    const Value args = eventArgs({ Value::ofInt((int)a), Value::ofInt((int)b) });
    if (i->compiled) i->compiled->onJointBroken((int)a, (int)b);
    else runEventOnLevel(*i, id, "OnJointBroken", 0, args);
    static const EventId ev = eventId("OnJointBroken");
    dispatchToListeners(id, ev, "OnJointBroken", args);
}

// Gameplay.Player's: a character reference (Ref), no element. PlayerHost fires them.
#define HE_HC_PLAYER_EVENT(fn, name, hook)                                      \
    void Runtime::fn(InstanceId id, uint32_t character)                         \
    {                                                                           \
        Inst* i = find(id);                                                     \
        if (!i) return;                                                         \
        const Value arg = Value::ofRef(character);                              \
        if (i->compiled) i->compiled->hook((int)character);                     \
        else runEventOnLevel(*i, id, name, 0, arg);                             \
        static const EventId ev = eventId(name);                                \
        dispatchToListeners(id, ev, name, arg);                                 \
    }
HE_HC_PLAYER_EVENT(fireOnPossessed, "OnPossessed", onPossessed)
HE_HC_PLAYER_EVENT(fireOnCharacterDestroyed, "OnCharacterDestroyed", onCharacterDestroyed)
#undef HE_HC_PLAYER_EVENT

// The animation notifies: one String argument (the notify's name), no element.
// Neither macro above fits — the value events carry an element, the entity events
// carry an int — and three of them is where a third macro finally earns itself,
// which is exactly what the comment above fireOnClipFinished said it did not.
#define HE_HC_STRING_EVENT(fn, name, hook)                                      \
    void Runtime::fn(InstanceId id, const std::string& s)                       \
    {                                                                           \
        Inst* i = find(id);                                                     \
        if (!i) return;                                                         \
        const Value arg = Value::ofString(s);                                   \
        if (i->compiled) i->compiled->hook(s);                                  \
        else runEventOnLevel(*i, id, name, 0, arg);                             \
        static const EventId ev = eventId(name);                                \
        dispatchToListeners(id, ev, name, arg);                                 \
    }
HE_HC_STRING_EVENT(fireOnAnimationNotify,      "OnAnimationNotify",      onAnimationNotify)
HE_HC_STRING_EVENT(fireOnAnimationNotifyBegin, "OnAnimationNotifyBegin", onAnimationNotifyBegin)
HE_HC_STRING_EVENT(fireOnAnimationNotifyEnd,   "OnAnimationNotifyEnd",   onAnimationNotifyEnd)
#undef HE_HC_STRING_EVENT

void Runtime::fireTick(InstanceId id, float dt)
{
    Inst* i = find(id);
    if (!i) return;
    if (i->compiled) i->compiled->onTick(dt);
    else runEventOnLevel(*i, id, "Tick", 0, Value::ofFloat(dt));
    static const EventId ev = eventId("Tick");
    dispatchToListeners(id, ev, "Tick", Value::ofFloat(dt));
}

void Runtime::fireFixedTick(InstanceId id, float dt)
{
    Inst* i = find(id);
    if (!i) return;
    if (i->compiled) i->compiled->onFixedTick(dt);
    else runEventOnLevel(*i, id, "FixedTick", 0, Value::ofFloat(dt));
    static const EventId ev = eventId("FixedTick");
    dispatchToListeners(id, ev, "FixedTick", Value::ofFloat(dt));
}

void Runtime::fireFixedTickAll(float dt)
{
    // Over a snapshot in creation order: a handler may create or destroy objects,
    // and iterating m_insts across that would be undefined behaviour.
    std::vector<InstanceId> ids;
    ids.reserve(m_insts.size());
    for (const auto& [id, inst] : m_insts) ids.push_back(id);
    std::sort(ids.begin(), ids.end());
    for (const InstanceId id : ids)
        if (alive(id)) fireFixedTick(id, dt);
}

std::vector<Runtime::ReleasedCompiled>
Runtime::releaseCompiled(const std::function<bool(const std::string& key)>& fromLibrary)
{
    std::vector<ReleasedCompiled> out;
    for (const auto& [id, inst] : m_insts)
        if (inst.compiled && inst.compiled->classKey() && fromLibrary(inst.compiled->classKey()))
            out.push_back({ id, inst.compiled->classKey() });   // a copy: the literal lives in the library
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.id < b.id; });

    // Every teardown first, while every object is still whole: one may call another.
    for (const ReleasedCompiled& r : out)
    {
        if (r.id == m_gameInstance) fireOnShutdown(r.id);
        else if (classKeyOf(r.id).rfind("level:", 0) == 0) fireOnLevelUnloaded(r.id);
        else fireDestruct(r.id);
    }
    // Every object of the library, not only those in `out`: one removed before or by a
    // teardown is still held until the next update (purgeDoomed), hidden from find().
    for (auto& [id, inst] : m_insts)
        if (inst.compiled && inst.compiled->classKey() && fromLibrary(inst.compiled->classKey()))
        {
            inst.compiled.reset();   // the library's own deleter, while it is mapped
            if (id == m_gameInstance) m_gameInstanceCompiled = nullptr;
        }
    return out;
}

void Runtime::restoreCompiled(const std::vector<ReleasedCompiled>& released)
{
    std::vector<InstanceId> rebuilt;
    for (const ReleasedCompiled& r : released)
    {
        Inst* i = find(r.id);
        if (!i) continue;
        CompiledPtr fresh = compiledClasses().create(r.key);
        if (!fresh) continue;
        i->compiled = std::move(fresh);
        i->compiled->bindContext(makeContext(r.id));
        if (r.id == m_gameInstance) m_gameInstanceCompiled = i->compiled.get();
        rebuilt.push_back(r.id);
    }
    // The start replays once every object is back, for the reason teardown ran first.
    for (const InstanceId id : rebuilt)
    {
        if (id == m_gameInstance) { fireOnInit(id); continue; }
        if (classKeyOf(id).rfind("level:", 0) == 0) { fireOnLevelLoaded(id); continue; }
        fireConstruct(id);
        if (instanceIsA(id, "Entity")) fireBeginPlay(id);
    }
}

void Runtime::fireOnWindowFocusChanged(InstanceId id, bool focused)
{
    Inst* i = find(id);
    if (!i) return;
    if (i->compiled) i->compiled->onWindowFocusChanged(focused);
    else runEventOnLevel(*i, id, "OnWindowFocusChanged", 0, Value::ofBool(focused));
    static const EventId ev = eventId("OnWindowFocusChanged");
    dispatchToListeners(id, ev, "OnWindowFocusChanged", Value::ofBool(focused));
}

void Runtime::fireOnLanguageChanged(InstanceId id, const std::string& language)
{
    Inst* i = find(id);
    if (!i) return;
    if (i->compiled) i->compiled->onLanguageChanged(language);
    else runEventOnLevel(*i, id, "OnLanguageChanged", 0, Value::ofString(language));
    static const EventId ev = eventId("OnLanguageChanged");
    dispatchToListeners(id, ev, "OnLanguageChanged", Value::ofString(language));
}

void Runtime::fireOnCheatDetected(InstanceId id, int reportId)
{
    Inst* i = find(id);
    if (!i) return;
    const Value arg = eventArgs({ antiCheatReportValue(reportId) });
    if (i->compiled) i->compiled->onCheatDetected(reportId);
    else runEventOnLevel(*i, id, "OnCheatDetected", 0, arg);
    static const EventId ev = eventId("OnCheatDetected");
    dispatchToListeners(id, ev, "OnCheatDetected", arg);
}

// ── The session's lifecycle (docs/gameplay-replication-plan.md §7.4) ─────────
// Six of the same shape as fireOnCheatDetected above: the compiled hook where
// there is one, the interpreted graph otherwise, and the listener dispatch
// either way — a graph may bind another instance's event, and that path does
// not care which backend the other instance runs on.

void Runtime::fireOnPlayerJoined(InstanceId id, int player)
{
    Inst* i = find(id);
    if (!i) return;
    const Value arg = Value::ofRef(static_cast<uint32_t>(player));   // the Player handle
    if (i->compiled) i->compiled->onPlayerJoined(player);
    else runEventOnLevel(*i, id, "OnPlayerJoined", 0, arg);
    static const EventId ev = eventId("OnPlayerJoined");
    dispatchToListeners(id, ev, "OnPlayerJoined", arg);
}

void Runtime::fireOnPlayerLeft(InstanceId id, int player)
{
    Inst* i = find(id);
    if (!i) return;
    const Value arg = Value::ofRef(static_cast<uint32_t>(player));   // the Player handle
    if (i->compiled) i->compiled->onPlayerLeft(player);
    else runEventOnLevel(*i, id, "OnPlayerLeft", 0, arg);
    static const EventId ev = eventId("OnPlayerLeft");
    dispatchToListeners(id, ev, "OnPlayerLeft", arg);
}

void Runtime::fireOnConnected(InstanceId id)
{
    Inst* i = find(id);
    if (!i) return;
    if (i->compiled) i->compiled->onConnected();
    else runEventOnLevel(*i, id, "OnConnected", 0, Value{});
    static const EventId ev = eventId("OnConnected");
    dispatchToListeners(id, ev, "OnConnected", Value{});
}

void Runtime::fireOnDisconnected(InstanceId id, int reason)
{
    Inst* i = find(id);
    if (!i) return;
    // One argument, the enum Net.Session.DisconnectReason (EngineEventDesc::args).
    Value why = Value::ofInt(reason);
    why.type = PinType::Enum;
    const Value arg = eventArgs({ why });
    if (i->compiled) i->compiled->onDisconnected(reason);
    else runEventOnLevel(*i, id, "OnDisconnected", 0, arg);
    static const EventId ev = eventId("OnDisconnected");
    dispatchToListeners(id, ev, "OnDisconnected", arg);
}

void Runtime::fireOnSessionStarted(InstanceId id)
{
    Inst* i = find(id);
    if (!i) return;
    if (i->compiled) i->compiled->onSessionStarted();
    else runEventOnLevel(*i, id, "OnSessionStarted", 0, Value{});
    static const EventId ev = eventId("OnSessionStarted");
    dispatchToListeners(id, ev, "OnSessionStarted", Value{});
}

void Runtime::fireOnSessionEnded(InstanceId id)
{
    Inst* i = find(id);
    if (!i) return;
    if (i->compiled) i->compiled->onSessionEnded();
    else runEventOnLevel(*i, id, "OnSessionEnded", 0, Value{});
    static const EventId ev = eventId("OnSessionEnded");
    dispatchToListeners(id, ev, "OnSessionEnded", Value{});
}

void Runtime::fireOnLanSessionsChanged(InstanceId id)
{
    Inst* i = find(id);
    if (!i) return;
    if (i->compiled) i->compiled->onLanSessionsChanged();
    else runEventOnLevel(*i, id, "OnLanSessionsChanged", 0, Value{});
    static const EventId ev = eventId("OnLanSessionsChanged");
    dispatchToListeners(id, ev, "OnLanSessionsChanged", Value{});
}

void Runtime::fireEvent(InstanceId id, const std::string& event, int elem, const Value& arg)
{
    Inst* i = find(id);
    if (!i) return;
    if (i->compiled)
        i->compiled->fireEvent(event, elem, arg);
    else
        runEventOnLevel(*i, id, event, elem, arg);
    // An event firing on an instance also reaches everyone bound to it, so
    // another class holding a reference can react (Unreal-style dispatchers).
    dispatchToListeners(id, event, arg);
}

void Runtime::emitEvent(InstanceId owner, const std::string& event, const Value& arg)
{
    // Dispatcher semantics: notify listeners only, not the owner's own nodes.
    dispatchToListeners(owner, event, arg);
}

void Runtime::bindEvent(InstanceId owner, const std::string& event, InstanceId listener)
{
    if (!find(owner) || !find(listener)) return;
    auto& vec = m_listeners[owner][eventId(event)];
    if (std::find(vec.begin(), vec.end(), listener) == vec.end())
        vec.push_back(listener);
}

void Runtime::dispatchToListeners(InstanceId owner, const std::string& name, const Value& arg)
{ dispatchToListeners(owner, eventId(name), name, arg); }

void Runtime::dispatchToListeners(InstanceId owner, EventId ev, const std::string& event,
                                  const Value& arg)
{
    if (m_dispatchDepth >= 32) return; // guard cross-instance event cycles (DEPTH)
    auto oit = m_listeners.find(owner);
    if (oit == m_listeners.end()) { if (m_dispatchDepth == 0) m_dispatchFires = 0; return; }
    auto eit = oit->second.find(ev);
    if (eit == oit->second.end()) { if (m_dispatchDepth == 0) m_dispatchFires = 0; return; }

    const std::vector<InstanceId> listeners = eit->second; // copy: fireEvent may re-bind
    ++m_dispatchDepth;
    for (InstanceId l : listeners)
    {
        if (l == owner || !find(l)) continue;
        // TOTAL budget per top-level cascade: the depth guard alone doesn't
        // bound work — each fireEvent can spawn TWO dispatch subtrees (an
        // EmitEvent in the handler + fireEvent's own trailing dispatch), so a
        // bind CYCLE of re-emitting listeners branches into ~2^32 fires. Cut
        // the whole cascade once the budget is spent, loudly.
        if (++m_dispatchFires > kMaxDispatchFires)
        {
            if (m_dispatchFires == kMaxDispatchFires + 1) // warn once per cascade
                hcError("event dispatch budget exceeded while dispatching '" + event +
                        "' — Bind/Emit cycle? aborting the event cascade");
            break;
        }
        fireEvent(l, event, 0, arg); // fires the listener's own Event node of that name
    }
    --m_dispatchDepth;
    if (m_dispatchDepth == 0) m_dispatchFires = 0; // cascade over — fresh budget
}

const Runtime::DispatchIndex& Runtime::dispatchOf(const Inst& i) const
{
    if (i.dispatch) return *i.dispatch;
    auto d = std::make_unique<DispatchIndex>();
    for (size_t lv = i.levels.size(); lv-- > 0; )
        for (const Node& n : i.levels[lv].nodes)
        {
            if (n.type == NodeType::Event)
                d->events[n.s].push_back({ lv, n.elem });
            // An Input Action node handles the events its action produces, so a
            // derived class binding one overrides the base's for that action —
            // the same leaf-first rule every other handler follows. Any element:
            // input is not bound to one.
            else if (n.type == NodeType::InputAction)
                for (const std::string& ev : inputActionEventNames(n))
                    d->events[ev].push_back({ lv, 0 });
            else if (n.type == NodeType::FunctionEntry)
                d->functions[n.s].push_back({ lv, &n });
        }
    i.dispatch = std::move(d);
    return *i.dispatch;
}

int Runtime::levelHandlingEvent(const Inst& i, const std::string& event, int elem) const
{
    const DispatchIndex& d = dispatchOf(i);
    const auto it = d.events.find(event);
    if (it == d.events.end()) return -1;
    for (const DispatchIndex::Handler& h : it->second)
        if (h.elem == 0 || h.elem == elem) return (int)h.level;
    return -1;
}

int Runtime::levelWithFunction(const Inst& i, const std::string& fn, bool publicOnly) const
{
    const DispatchIndex& d = dispatchOf(i);
    const auto it = d.functions.find(fn);
    if (it == d.functions.end()) return -1;
    for (const DispatchIndex::Function& f : it->second)
    {
        if (publicOnly && f.entry->access != 0) continue;   // private to its own class
        return (int)f.level;
    }
    return -1;
}

void Runtime::runEventOnLevel(Inst& i, InstanceId id, const std::string& event,
                              int elem, const Value& arg)
{
    const int lv = levelHandlingEvent(i, event, elem);
    if (lv < 0) return;
    Runner r(i.levels[lv], contextFor(i, id, (size_t)lv));
    r.fireEvent(event, elem, arg);
}

bool Runtime::callFunction(InstanceId id, const std::string& fn, bool requirePublic,
                           const std::vector<Value>& args, std::vector<Value>* results)
{
    Inst* i = find(id);
    if (!i) return false;
    // Cross-runner recursion guard. kMaxDepth/kMaxSteps live PER RUNNER, but
    // every Call Function (Ref) edge builds a fresh one with a fresh budget —
    // F calling itself via Get Self, or A.f ↔ B.g ping-pong, would otherwise
    // recurse natively until the process stack blows, in PIE and in packaged
    // builds alike. 64 nested cross-instance calls is far beyond any
    // legitimate graph.
    if (m_callDepth >= kMaxCallDepth)
    {
        hcError("call depth limit hit calling '" + fn +
                "' — recursive Call Function chain aborted");
        return false;
    }
    ++m_callDepth;
    bool ok = false;
    if (i->compiled)
        ok = i->compiled->callFunction(fn, requirePublic, args, results);
    else if (const int lv = levelWithFunction(*i, fn, /*publicOnly=*/false); lv >= 0)
    {
        Runner runner(i->levels[lv], contextFor(*i, id, (size_t)lv));
        ok = runner.callFunction(fn, requirePublic, args, results);
    }
    --m_callDepth;
    return ok;
}

} // namespace HorizonCode
