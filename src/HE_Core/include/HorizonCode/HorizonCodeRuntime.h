#pragma once
#include <cstdint>
#include <Types/Defines.h>
#include "HorizonCode.h"
#include "HorizonCodeCompiled.h"
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// ── HorizonCode::Runtime ─────────────────────────────────────────────────────
// The single, central interpreter host for HorizonCode. Instead of each engine
// system (UI widgets, the level script, …) owning its own graphs, variable
// stores and Runners, they all register their scripts here as *instances*. The
// runtime owns each instance's graph + private variable state and is the one
// place that executes interpreted HorizonCode.
//
//   • An InstanceId doubles as a *reference* to a running script — the basis for
//     cross-class delegation (a widget calling a public function on the level,
//     the GameInstance, etc.). Private variables/functions stay private to their
//     instance; only public functions are reachable through callFunction with
//     requirePublic.
//   • Domain side effects (reading/writing a widget element's properties,
//     show/hide) are supplied by the owning system as HostBindings — the runtime
//     stays domain-agnostic, exactly like HorizonCode::Context.
//
// This is the foundation the reference-based event dispatchers and the app-wide
// GameInstance build on.

namespace HorizonCode {

using InstanceId = uint32_t;   // 0 = invalid; also a live-script reference/handle

// Per-instance domain bindings. One set can back many instances of the same
// kind (e.g. every widget routes to the WidgetManager, disambiguated by id).
// All optional — the runtime null-checks. A level script binds none of these.
struct HostBindings
{
    std::function<Value(InstanceId id, int elem, const std::string& prop)>              getProperty;
    std::function<void (InstanceId id, int elem, const std::string& prop, const Value&)> setProperty;
    // The same two on a REFERENCED instance, addressing the element by NAME —
    // an id belongs to the asset that authored it, and a reference points at
    // one this graph did not. `target` is where they differ from the pair
    // above: those act on the instance that is running, these on the one the
    // Target pin names. Unbound (a host with no elements) reads as nothing and
    // writes nothing, like every other binding here.
    std::function<Value(InstanceId target, const std::string& elem, const std::string& prop)>
        getPropertyOn;
    std::function<void (InstanceId target, const std::string& elem, const std::string& prop,
                        const Value&)> setPropertyOn;
    std::function<void (InstanceId id)> showSelf;
    std::function<void (InstanceId id)> hideSelf;
    // A widget's: the WidgetElement handle of element `elem` of instance `id`
    // (its Event nodes' Element pin, Context::elementHandle).
    std::function<int  (InstanceId id, int elem)> elementHandle;
    // Told of every engine event fired at the instance, before its own graph
    // runs: the widget host hands its element events on to Lua and Python
    // (WidgetManager::setScriptEventSink). `arg` is the value the graph gets.
    std::function<void (InstanceId id, const char* event, int elem, const Value& arg)> onEvent;
};

// Which class an instance IS — the thing a Ref alone never said. Without it the
// runtime knows an instance's graph but not where the graph came from, so there
// is nothing for a Cast to compare against.
//
// `key` is the canonical class key, spelled exactly like CompiledClassTable's:
// the content-relative asset path for a class or widget, "__game_instance__" for
// the GameInstance, "level:<uuid>" for a level script. `baseClass` is the
// engine taxonomy row (HorizonCode.h engineClasses()); empty reads as "Object".
//
// Both default to empty so existing callers — and every test that just wants a
// graph to run — keep compiling. An instance with no key is simply castable to
// nothing but its base class, which is the honest answer for one nobody named.
struct ClassIdentity
{
    std::string key;
    std::string baseClass;
    // The HorizonCode classes this one derives from, NEAREST FIRST. Resolved
    // at load time (HcClassResolve.h) because the runtime cannot read an
    // asset — and because a class's ancestry cannot change under a running
    // instance anyway. Empty for a class that derives from an engine row
    // directly, which is every class that predates inheritance.
    std::vector<std::string> chain;
};

class HE_API Runtime
{
public:
    Runtime() = default;
    // Instances hold move-only compiled backends (CompiledPtr); spell that out
    // explicitly rather than relying on implicit deletion — MSVC's STL hard-errors
    // deep in <list> trying to instantiate unordered_map's copy-assign otherwise.
    Runtime(const Runtime&)            = delete;
    Runtime& operator=(const Runtime&) = delete;
    Runtime(Runtime&&)                 = default;
    Runtime& operator=(Runtime&&)      = default;

    // Register a running script. The runtime takes ownership of the graph (so a
    // caller's container reallocating can't dangle execution) and seeds the
    // instance's private variable store from the graph's declared defaults.
    InstanceId add(Graph graph, HostBindings bindings = {}, ClassIdentity cls = {});

    // ── Element references (Get Element) ─────────────────────────────────────
    // A Ref to one element of a running widget: the handle Get/Set (Ref) read
    // and write that element's properties through, the same nodes that reach a
    // class's public variables. The high bit keeps the handle space apart from
    // instance ids (which count up from 1), so no element handle can ever name
    // an instance. Stable per (owner, element) — two Get Elements of one label
    // compare equal — and it reads as null once the owner is gone.
    static constexpr InstanceId kElementRefBit = 0x80000000u;
    static bool isElementRef(InstanceId h) { return (h & kElementRefBit) != 0; }
    // 0 when `owner` is not a live instance.
    InstanceId elementRef(InstanceId owner, int elem);

    // The same, for a class with an inheritance chain: one graph per class,
    // ROOT FIRST, the class itself last. `add` is this with a single level.
    InstanceId addLevels(std::vector<Graph> levels, HostBindings bindings = {},
                         ClassIdentity cls = {});
    // Register a COMPILED script instance (ahead-of-time generated C++, see
    // HorizonCodeCompiled.h). Behaves exactly like add(): same id space, same
    // Context wiring, same delegation/GC participation. Returns 0 on null.
    // An omitted `cls` is filled in from the instance itself — a generated class
    // already knows its classKey() and baseClassKey(), so callers on that path
    // never have to repeat them.
    InstanceId addCompiled(CompiledPtr inst, HostBindings bindings = {}, ClassIdentity cls = {});

    // ── class identity ───────────────────────────────────────────────────────
    // Is `id` an instance of `classKey` — either exactly that class, or a class
    // derived from that engine base? This is what the Cast node runs on, and it
    // is deliberately ONE function for both backends: an interpreted and a
    // compiled instance must answer identically, or the codegen parity harness
    // would be comparing two different languages.
    bool instanceIsA(InstanceId id, const std::string& classKey) const;
    // The instance's class key / engine base ("" when it was registered without
    // one). Tooling and the Cast node's diagnostics; not a hot path.
    const std::string& classKeyOf(InstanceId id) const;
    const std::string& baseClassOf(InstanceId id) const;
    // The instance as a compiled object (generated or native class); null when
    // it runs interpreted, was destroyed or never existed.
    CompiledInstance* compiledOf(InstanceId id) const;

    // ── hot reload of a game library (GameLogicLoader::reload) ──────────────
    // A native object's code, vtable and deleter live in its library, so none
    // may outlive the unload. releaseCompiled runs while the old library is
    // still mapped: every instance whose compiled class key `fromLibrary` claims
    // hears its teardown (OnShutdown for the Game Instance, OnLevelUnloaded for
    // a level script, Destruct for the rest) and loses its object. The INSTANCE
    // stays, under the same id, so hosts, entities, watches, timers and refs to
    // it are untouched. restoreCompiled, after the new library loaded, gives each
    // a fresh object of its class and replays the start (OnInit / OnLevelLoaded /
    // Construct, then BeginPlay for an Entity class), so Play goes on with the
    // new code from a fresh state. A class the new library lacks leaves the
    // instance bare: it answers nothing, like an engine-made Player.
    struct ReleasedCompiled { InstanceId id; std::string key; };
    std::vector<ReleasedCompiled> releaseCompiled(const std::function<bool(const std::string& key)>& fromLibrary);
    void restoreCompiled(const std::vector<ReleasedCompiled>& released);

    // ── the scene entity an instance owns (Entity classes) ───────────────────
    // Deliberately an opaque uint32: HE_Core knows nothing about entt, and this
    // is the whole of what it needs to know. EntityHost (HE_Scene) sets it when
    // it binds an instance to an entity; 0 = this instance owns none.
    void     setOwnedEntity(InstanceId id, uint32_t entity);
    uint32_t ownedEntity(InstanceId id) const;
    void       remove(InstanceId id);
    // Fire the instance's "Destruct" lifecycle event, then remove it — the
    // teardown counterpart to the "Construct" fired on create. Use this (not
    // remove) whenever an object/widget is intentionally destroyed so its
    // destructor graph runs; no-op if the id is already gone.
    //
    // Extract on Destruct (docs/state-driven-data-exchange-design.md §3.4):
    // between its own Destruct and the unregistering, the instance's extract
    // struct is built (buildExtract) and sent as "OnDestroyed" to every
    // instance bound to it — never to the instance itself. Instances that only
    // go through remove() or clear() send nothing.
    void       destroy(InstanceId id);
    // The value Extract on Destruct would send for `id` right now: its class's
    // struct filled from its variables, members nobody maps at the struct
    // default. An empty Value when the class extracts nothing or the struct is
    // not registered. Interpreted: from the leaf-most level that names a
    // struct; compiled: the generated extractOnDestruct. Public for the parity
    // suite and tools; destroy() is the one caller that matters.
    Value      buildExtract(InstanceId id);
    bool       alive(InstanceId id) const;
    // Drop every instance (whole-runtime teardown).
    void       clear();
    size_t     count() const { return m_insts.size() - m_doomed.size(); } // live only

    // The instance's graph (for hosts that inspect it). Returns a shared empty
    // graph when the id is unknown — and for compiled instances, which carry no
    // graph. Hosts that only need the Event bindings use eventBindingsOf, which
    // serves both backends.
    const Graph& graphOf(InstanceId id) const;
    // The graph of ONE level of the instance's inheritance chain (root first,
    // the class itself last — see classKeyAtLevel). A stopped run names its
    // level (SuspendedRun::level), and an inherited call stops in an
    // ancestor's graph, whose node ids mean nothing in the leaf's. Same shared
    // empty graph for an unknown id, a compiled instance or a level past the
    // chain.
    const Graph& graphAt(InstanceId id, size_t level) const;

    // The instance's host-firable events — one entry per Event node (interpreted)
    // or per CompiledEventInfo (compiled). Backend-agnostic replacement for
    // scanning graphOf(...).nodes (e.g. WidgetManager interactivity).
    struct EventBinding { std::string name; int elem = 0; };
    std::vector<EventBinding> eventBindingsOf(InstanceId id) const;

    // Private per-instance variable state.
    Value getVariable(InstanceId id, const std::string& name) const;
    void  setVariable(InstanceId id, const std::string& name, const Value& v);
    // The same write from OUTSIDE the instance, with Set (Ref)'s rule: only a
    // public instance variable is reachable (interpreted or compiled). false =
    // no such instance, or no public variable of that name — nothing written,
    // and saying so is the caller's business.
    bool  setPublicVariable(InstanceId id, const std::string& name, const Value& v);
    // …and the read with Get (Ref)'s rule, for the frontends that are not a
    // graph (hc.getJson, the native module's reader). false = no such instance
    // or no public variable of that name; `out` is then left alone.
    bool  getPublicVariable(InstanceId id, const std::string& name, Value& out) const;
    bool  isPublicVariable(InstanceId id, const std::string& name) const;
    // Reset an instance's variables to its graph's declared defaults (used to
    // give the persistent GameInstance a fresh start each play session).
    void  reseedVariables(InstanceId id);
    // Read-only view of an instance's variable store (tooling / tests).
    // Interpreted instances only — for a compiled instance this exposes just the
    // overflow store; use variablesSnapshot for the full backend-agnostic view.
    const std::unordered_map<std::string, Value>& variablesOf(InstanceId id) const;
    // Materialized name→value map for either backend (compiled: declared members
    // via reflection + overflow entries). Tooling/tests; not for hot paths.
    std::unordered_map<std::string, Value> variablesSnapshot(InstanceId id) const;

    // ── Replicated variables (docs/gameplay-replication-plan.md §6.1) ────────
    // Which of this instance's variables the authority sends to its clients,
    // and which of those call OnRep_<Name> when one arrives. INSTANCE variables
    // only (scope == 0) — a function-local has nobody to replicate to.
    //
    // Order is the wire order, and it is therefore part of the protocol rather
    // than a convenience: the property table sends these names once and every
    // delta afterwards addresses them by INDEX. Base classes first, each level's
    // own declaration order after that — the order the graph chain has, which
    // both peers derive from the same assets.
    //
    // It lives HERE, on the Runtime, and not in the replicator, because it is
    // the one question whose answer differs between the two backends: an
    // interpreted instance keeps its declarations in graphAt(level).variables, a
    // generated one in varInfos(). A caller that had to know which it was
    // holding would be a caller that gets it wrong for one of them.
    struct ReplicatedVar { std::string name; PinType type; bool notify = false; };
    std::vector<ReplicatedVar> replicatedVariablesOf(InstanceId id) const;

    // ── Save Game variables (Variable::saveGame, entity.saveState) ───────────
    // The names of this instance's variables a savegame captures. Same shape
    // and same reason to live here as replicatedVariablesOf: interpreted
    // instances declare them in their graphs, generated ones in varInfos().
    // INSTANCE variables only, never a Ref (isSaveableType); a name declared at
    // two levels appears once. Order is declaration order, base classes first —
    // the save itself is name-keyed, so it carries no meaning beyond being
    // deterministic.
    std::vector<std::string> savedVariablesOf(InstanceId id) const;

    // ── Pull on Construct (docs/state-driven-data-exchange-design.md §2) ─────
    // Every registration — add, addLevels, addCompiled — ends by copying each
    // variable that names a pull source over its default, BEFORE any host fires
    // the instance's first event. That is the whole guarantee: PreConstruct,
    // Construct, BeginPlay and OnLevelLoaded see the pulled value or the
    // default, never something in between. Once: a later change at the source
    // does not follow. The Game Instance is registered without it (it would be
    // its own source, and fireInit reseeds it anyway).
    //
    // What happened, per pulling variable, for tests and tools. `reason` is the
    // sentence the log warned with (pullFailureText), empty when it pulled.
    struct PullOutcome
    {
        std::string name;
        bool        pulled = false;
        PullFailure why    = PullFailure::None;
        std::string reason;
    };
    std::vector<PullOutcome> pulledVariablesOf(InstanceId id) const;
    // Who created this instance: the instance whose Create Object, Create
    // Widget or engine-API call was running when it was registered. 0 for one
    // placed in the level, the Game Instance, the level script, and anything
    // spawned from outside HorizonCode. The id may since have died — alive()
    // says so.
    InstanceId creatorOf(InstanceId id) const;

    // ── Bind To (docs/bind-to-variable-binding-plan.md §3) ───────────────────
    // A variable whose pull is marked Variable::bindTo stays bound to its source
    // for the instance's whole life. The bindings are made at registration, in
    // the same pass that pulls; the Game Instance binds nothing (it registers
    // without a pull). The host calls exchangeState() ONCE PER FRAME, at the
    // frame's end — after every script of the frame has run, before anything is
    // drawn — and each binding whose source value moved since the last compare
    // (or whose source is another instance now) writes the new value into its
    // variable. A source that did not move writes nothing, so a local write to
    // a bound variable stays until the source changes again.
    //
    // Chains (A bound to B bound to C) settle within one call; a cycle stops
    // after kMaxBindRounds rounds with one warning and continues next frame.
    // Returns how many variables were written plus how many rounds ran change
    // handlers (Notify on Change, below), so an event-driven host knows whether
    // to redraw (0 = nothing moved and nothing ran).
    int exchangeState();
    // Each binding of `id`, for tests and tools: where it looks now (`boundTo`,
    // 0 while it rests or waits for a null reference) and why it rests (`why`,
    // None while bound or waiting).
    struct BindOutcome
    {
        std::string name;
        std::string source;          // Variable::pullSource
        InstanceId  boundTo = 0;
        PullFailure why     = PullFailure::None;
    };
    std::vector<BindOutcome> boundVariablesOf(InstanceId id) const;

    // ── Notify on Change (docs/bind-to-variable-binding-plan.md §4) ──────────
    // A variable marked Variable::notifyChange is watched from registration on.
    // exchangeState() compares it with what it held at the previous compare and,
    // when it moved, calls the owner's private OnChanged_<Name>(Old) (silently
    // nothing when the class has none) and sends "<Name>Changed" with the NEW
    // value to every instance bound to the owner per Bind Event (directly, typed
    // per listener, never passed on to the listener's listeners). The first
    // compare an instance appears in only takes the baseline: defaults, pulls,
    // spawn values and whatever Construct set are its starting state. A Bind To
    // push always reports, the first one included.
    //
    // Script frontends subscribe through watch(): the same compare, without the
    // HorizonCode side (no OnChanged_, no <Name>Changed), reported through
    // onVariableChanged. Only PUBLIC instance variables can be watched — the
    // door Get (Ref) uses. `token` belongs to the caller (one per script
    // instance, say); unwatch(token) drops all of its subscriptions. False =
    // no such instance or no such public variable.
    bool watch(InstanceId owner, const std::string& var, uint64_t token);
    void unwatch(uint64_t token);
    void unwatch(InstanceId owner, const std::string& var, uint64_t token);
    // Every subscription whose token `drop` says yes to — a host that hands
    // out tokens by kind sweeps a whole kind when its frontend goes away.
    void unwatchIf(const std::function<bool(uint64_t token)>& drop);
    // Called once per reported change of a variable somebody watch()ed, after
    // the HorizonCode side of it. One hook, set by the host, like the debug hooks.
    // `tokens` are the subscribers to hand it to.
    std::function<void(InstanceId owner, const std::string& var, const Value& old,
                       const Value& now, const std::vector<uint64_t>& tokens)> onVariableChanged;

    // ── One function's multiplayer face (plan §7.6) ─────────────────────────
    // Here for exactly the reason replicatedVariablesOf is: it is the question
    // whose answer differs between the two backends — an interpreted instance
    // keeps its FunctionEntry nodes in graphAt(level), a generated one in
    // funcInfos() — and a caller that had to know which it was holding is a
    // caller that gets it wrong for one of them.
    //
    // Resolved leaf-first across the instance's levels, like every other member
    // lookup: a derived class that re-declares a function decides its Run On.
    // `found` false means no level has it, which is what the router logs and
    // drops on. `params` is empty for a generated class whose codegen predates
    // funcInfos(), and the router treats an empty list as "no signature to
    // check against" rather than "a function of no arguments" — the two differ,
    // and guessing would reject every honest call.
    struct FunctionSignature
    {
        bool                 found     = false;
        std::uint8_t         runOn     = 0;
        bool                 anyClient = false;
        bool                 hasParams = false;   // was a parameter list available at all
        std::vector<PinType> params;
        // Whether each parameter is a CONTAINER. Parallel to `params`, and its
        // own vector rather than a richer element type because that is what
        // both backends can answer: an interpreted entry reads FuncParam, a
        // generated one a second static table. A function that declares an
        // array parameter has to accept an array, or every honest call to it
        // is refused as a forgery.
        std::vector<bool>    paramIsArray;
    };
    FunctionSignature functionSignatureOf(InstanceId id, const std::string& fn) const;

    // Fire an event on ONE instance. `elem` targets a widget element (0 = any).
    // `arg` feeds the event's data output when it has one.
    void fireEvent(InstanceId id, const std::string& event, int elem = 0, const Value& arg = {});

    // Advance latent flow (Delay nodes): decrement every pending resume and run
    // the expired ones. The app calls this once per frame (game update / PIE
    // tick) on its runtime; an un-ticked runtime simply never resumes.
    //
    // TWO clocks, because a Delay can be either: `dt` is game time (already
    // scaled by HE::impl::time, so a pause stops these waits), `unscaledDt` is
    // real frame time for the Delays whose Real Time pin is set — the only ones
    // that may still finish while the game is paused. Omitting the second
    // argument means "same clock for both", which is what every caller that has
    // no notion of a time scale (tests, tools) wants.
    void update(float dt, float unscaledDt = -1.0f);

    // Run a function on an instance, passing `args` and copying its return values
    // into `results` (when non-null). requirePublic enforces the access modifier
    // for calls that cross a class boundary (another script / the scripting API).
    // Returns false when the instance/function is missing, or it is private and
    // requirePublic is set.
    bool callFunction(InstanceId id, const std::string& fn, bool requirePublic = true,
                      const std::vector<Value>& args = {}, std::vector<Value>* results = nullptr);

    // ── Reference-based delegation (Unreal-style event dispatchers) ───────────
    // Subscribe `listener` to `owner`'s `event`: when the owner fires that event,
    // the listener's own Event node of the same name fires too (with the arg).
    // Both instances must exist; a listener is auto-unbound when removed.
    void bindEvent(InstanceId owner, const std::string& event, InstanceId listener);
    // Broadcast `event` from `owner` to everyone bound to it (does NOT fire the
    // owner's own nodes — that is what fireEvent does). This is the EmitEvent node.
    void emitEvent(InstanceId owner, const std::string& event, const Value& arg = {});

    // The app-wide GameInstance: a single always-present script referenced from
    // any graph via the Get Game Instance node. setGameInstance registers/
    // replaces it; gameInstance() is its handle (0 when none).
    InstanceId setGameInstance(Graph graph, HostBindings bindings = {});
    InstanceId setGameInstanceCompiled(CompiledPtr inst, HostBindings bindings = {});
    InstanceId gameInstance() const { return m_gameInstance; }

    // ── the engine's own events, without a name ─────────────────────────────
    // Same delivery as fireEvent(id, "OnClicked", elem, …) — a compiled
    // instance takes the hook, an interpreted one the Runner, and either way
    // everyone bound to this instance still hears it. The difference is that
    // the caller never builds the string, and the compiled side never compares
    // one. The name still exists here, for the interpreted path and for the
    // listener list, which is keyed by it.
    void fireOnClicked(InstanceId id, int elem);
    void fireOnPressed(InstanceId id, int elem);
    void fireOnReleased(InstanceId id, int elem);
    void fireOnHoverEnter(InstanceId id, int elem);
    void fireOnHoverExit(InstanceId id, int elem);
    void fireOnFocused(InstanceId id, int elem);
    void fireOnUnfocused(InstanceId id, int elem);
    void fireOnTextChanged(InstanceId id, int elem, const std::string& text);
    void fireOnTextCommitted(InstanceId id, int elem, const std::string& text);
    void fireOnValueChanged(InstanceId id, int elem, float value);
    void fireOnCheckChanged(InstanceId id, int elem, bool checked);
    void fireOnSelectionChanged(InstanceId id, int elem, int index);
    // List rows: fill this one in, and open this one. Both carry the ITEM index.
    void fireOnRowBind(InstanceId id, int elem, int index);
    void fireOnRowActivated(InstanceId id, int elem, int index);
    // A table's column title, by column index. Sorting is the owner's business.
    void fireOnHeaderClicked(InstanceId id, int elem, int column);
    // A tree's node folded open or shut, by NODE index.
    void fireOnNodeToggled(InstanceId id, int elem, int node);
    void fireOnRightClicked(InstanceId id, int elem);
    // A file dropped from the desktop — the payload is its absolute path, and
    // elem 0 means the window itself took it (nothing under the pointer accepts).
    void fireOnFileDropped(InstanceId id, int elem, const std::string& path);
    // An entry in the tray menu was chosen (elem 0: the tray belongs to the
    // application, not to any element).
    void fireOnTrayItem(InstanceId id, int elem, const std::string& itemId);
    // …and one in the menu bar (elem 0 for the same reason).
    void fireOnMenuItem(InstanceId id, int elem, const std::string& itemId);
    // A second window has closed (elem 0: a window belongs to the application,
    // not to any element). The payload is the Window Platform.Window.open handed back.
    void fireOnWindowClosed(InstanceId id, int elem, int windowId);
    // An HTTP request this application started has been answered (elem 0: it
    // belongs to the application). The payload is the TICKET, not the answer —
    // an event carries one value and a response is four, so the readers
    // (http.status, http.body, …) say what came back.
    void fireOnHttpResponse(InstanceId id, int elem, int ticket);
    // A path this application asked fs.watch about has appeared, vanished or
    // changed (elem 0: it belongs to the application). The payload is the PATH
    // in the spelling the watch used, so the graph can hand it straight back to
    // fs.readText; whether it now exists, and how big it is, are the readers'
    // job for the same reason the HTTP ticket leaves that to its own.
    void fireOnFileChanged(InstanceId id, int elem, const std::string& path);
    // A timer this application started has come due (elem 0: it belongs to the
    // application). The payload is the HANDLE, which is what tells two timers
    // apart — the same trade the HTTP ticket and the watched path make.
    void fireOnTimer(InstanceId id, int elem, int handle);
    // A link in a rich-text label — the payload is the id the markup gave it.
    void fireOnLinkClicked(InstanceId id, int elem, const std::string& linkId);
    // A day was picked in a calendar. The payload is "YYYY-MM-DD": the one
    // spelling of a date that no locale disagrees about, and the only one a
    // parser on the other end can be sure of.
    void fireOnDateChanged(InstanceId id, int elem, const std::string& isoDate);
    // A colour was picked. Its own event rather than OnValueChanged, because a
    // colour is four numbers and the pin type for it already exists.
    void fireOnColorChanged(InstanceId id, int elem, const glm::vec4& color);
    // Dragging inside the application. OnDragMoved's point is the pointer in
    // the source widget's canvas units; OnDragEnter's and OnDrop's payload is
    // what the SOURCE said it was; OnDragEnded's bool is whether anything took
    // it.
    void fireOnDragStarted(InstanceId id, int elem);
    void fireOnDragMoved(InstanceId id, int elem, const glm::vec2& canvasPos);
    void fireOnDragEnded(InstanceId id, int elem, bool accepted);
    void fireOnDragEnter(InstanceId id, int elem, const std::string& payload);
    void fireOnDragLeave(InstanceId id, int elem);
    void fireOnDrop(InstanceId id, int elem, const std::string& payload);
    // An animation reached its target. `prop` is the designer's name ("Text
    // Color"); the event carries it as the engine enum UI.WidgetProperty. A
    // name that is no WidgetProperty is not fired (0 would be RenderOpacity).
    void fireOnAnimationFinished(InstanceId id, int elem, const std::string& prop);
    // An authored CLIP reached its end — the payload is the clip's name. Its
    // own event, because a clip belongs to the widget and a tween to one
    // element, and a graph waiting for one must not hear the other.
    void fireOnClipFinished(InstanceId id, const std::string& clip);
    // A dialog, popup or menu closing — the whole widget, so no element.
    void fireOnDismissed(InstanceId id);
    // Widgets only — WidgetManager fires it for the host and every embed before
    // the first fireConstruct of any of them.
    void firePreConstruct(InstanceId id);
    void fireConstruct(InstanceId id);
    void fireDestruct(InstanceId id);
    void fireBeginPlay(InstanceId id);
    void fireTick(InstanceId id, float dt);
    // One step of the project's fixed tick (HE::runFixedTicks): the one
    // instance, or every live one (a snapshot, so a handler may create or
    // destroy objects; what it creates hears the next step).
    void fireFixedTick(InstanceId id, float dt);
    void fireFixedTickAll(float dt);
    void fireOnInit(InstanceId id);
    void fireOnShutdown(InstanceId id);
    void fireOnWindowFocusChanged(InstanceId id, bool focused);
    void fireOnLanguageChanged(InstanceId id, const std::string& language);
    // An anti-cheat report ticket (docs/anti-cheat-plan.md §5.4). Fired on the
    // Game Instance, the level script and the Entity class the report names.
    void fireOnCheatDetected(InstanceId id, int reportId);
    // The multiplayer session's lifecycle (docs/gameplay-replication-plan.md
    // §7.4). Fired on the Game Instance and the level script, like the report
    // above; NetEvents::dispatch is the one place that decides who hears what,
    // so the packaged game and the editor's play mode cannot drift.
    // `player` is the public API's Player handle (HE::impl::net::playerHandle).
    void fireOnPlayerJoined(InstanceId id, int player);
    void fireOnPlayerLeft(InstanceId id, int player);
    void fireOnConnected(InstanceId id);
    void fireOnDisconnected(InstanceId id, int reason);
    void fireOnSessionStarted(InstanceId id);
    void fireOnSessionEnded(InstanceId id);
    // The LAN browser's list changed (Net.Session.onLanSessionsChanged).
    void fireOnLanSessionsChanged(InstanceId id);
    void fireOnLevelLoaded(InstanceId id);
    void fireOnLevelUnloaded(InstanceId id);
    // Physics contacts (Entity classes). `other` is the other entity's id.
    // Overlap = a trigger was involved.
    void fireOnBeginOverlap(InstanceId id, uint32_t other);
    void fireOnEndOverlap(InstanceId id, uint32_t other);
    // The public API's contact events: the enter with the Physics.Contact struct
    // (point, normal, relativeVelocity, impulse), the exit with the other entity only.
    void fireOnCollisionEnter(InstanceId id, uint32_t other, const Value& contact);
    void fireOnCollisionExit(InstanceId id, uint32_t other);
    // World.Water's events: which entity went in / came out, its speed through the
    // surface and its centre of mass.
    void fireOnEnterWater(InstanceId id, uint32_t entity, float speed, const glm::vec3& position);
    void fireOnLeaveWater(InstanceId id, uint32_t entity, float speed, const glm::vec3& position);
    // Physics.Joint's: the joint entity `a` owned (tied to `b`) broke and is gone.
    void fireOnJointBroken(InstanceId id, uint32_t a, uint32_t b);
    // Gameplay.Player's (a Player class): it took `character` over / the character
    // it drove was destroyed. PlayerHost notices both and fires them.
    void fireOnPossessed(InstanceId id, uint32_t character);
    void fireOnCharacterDestroyed(InstanceId id, uint32_t character);
    // Animation notifies (Entity classes and animator sync graphs). The payload
    // is the notify's NAME and nothing else — that is all one carries. Fire is
    // the point event, Begin/End the two edges of a notify state.
    void fireOnAnimationNotify(InstanceId id, const std::string& name);
    void fireOnAnimationNotifyBegin(InstanceId id, const std::string& name);
    void fireOnAnimationNotifyEnd(InstanceId id, const std::string& name);

    // Scene-switch garbage collection: keep `root` and every instance reachable
    // from it through Ref-typed variables, remove all others. Called on scene
    // teardown with the GameInstance as root, so only objects the GameInstance
    // still holds persist across levels — scene-scoped ones are dropped.
    void retainOnlyReachableFrom(InstanceId root);

    // World-level services forwarded into every instance's Context so any graph
    // can spawn/manage widgets and instantiate HorizonCode classes. The app binds
    // these to the current world's WidgetManager + ContentManager (+ this runtime).
    struct Services
    {
        // `spawn`: the Create Widget node's Expose on Spawn values, for the
        // widget to take before its PreConstruct (see Context::createWidget).
        std::function<int(const std::string& assetPath, const SpawnValues& spawn)> createWidget;
        std::function<void(int)> showWidget;
        std::function<void(int)> hideWidget;
        std::function<void(int)> destroyWidget;
        // position/rotationEuler are 3 floats each, or nullptr for "spawn where
        // the class authored it" (see Context::createObject — a zero vector is
        // NOT the same thing, which is why these are pointers).
        std::function<uint32_t(const std::string& classPath,
                               const float* position,
                               const float* rotationEuler)> createObject;
        std::function<void(uint32_t)> destroyObject;
        // Generic engine-API dispatch, forwarded to every instance's Context so any
        // EngineCall node reaches the HE::impl registry. The app binds it to the
        // current world's registry Ctx (world/physics/content).
        // `self` is the instance whose graph made the call. The engine API
        // needs it for the handful of rows that answer "who am I" — which
        // scene entity this object sits on, above all — and world state alone
        // cannot say. 0 means the call came from outside HorizonCode.
        std::function<std::vector<Value>(InstanceId self, const std::string& apiId,
                                         const std::vector<Value>& args)> callApi;
        // The Ctx callApi builds for `self`, handed out for a direct call from
        // generated C++ (Context::apiCtx). A host binds both from the ONE place
        // that fills its Ctx, so a direct call and a dispatched one cannot see
        // different worlds. Unbound = direct calls get the null Ctx.
        std::function<void(InstanceId self, HE::impl::Ctx& out)> apiCtx;
    };
    void setServices(Services s) { m_services = std::move(s); }

    // Who is creating, for a call that does not go through callApi: generated
    // C++ calling HE::impl directly pushes itself here for as long as its call
    // runs (Engine::Scripting::HorizonCode::Scope), so an object it spawns names it as its Creator
    // exactly like one spawned through an EngineCall node. Pairs strictly.
    void pushCreator(InstanceId id) { m_creatorStack.push_back(id); }
    void popCreator() { if (!m_creatorStack.empty()) m_creatorStack.pop_back(); }

    // ── Multiplayer: route a runOn ≠ Local call (plan §7.2) ─────────────────
    // Forwarded into every instance's Context as Context::rpcRoute, with `self`
    // in front for the same reason Services::callApi carries it: the router
    // answers per ENTITY, and only the instance says which one. TRUE = it is on
    // the wire, do not run it here.
    //
    // Unbound means every function runs locally whatever its Run On says, which
    // is the honest answer for a runtime with no session under it — a tool, a
    // test, the editor's asset preview.
    //
    // ITS OWN SETTER and not a field in Services, deliberately: a session
    // installs this when it starts and removes it when it ends, while the
    // application fills Services once at startup. Sharing the struct would mean
    // each side reading the other's half back before writing, and whichever
    // wrote last would silently erase the other — a hook that vanishes when a
    // level loads is exactly the bug nobody finds.
    using RpcRouteFn = std::function<bool(InstanceId self, const std::string& fn,
                                          const std::vector<Value>& args,
                                          std::uint8_t runOn, bool anyClient)>;
    void setRpcRoute(RpcRouteFn fn) { m_rpcRoute = std::move(fn); }
    bool hasRpcRoute() const { return static_cast<bool>(m_rpcRoute); }

    // ── Execution trace (debugging) ──────────────────────────────────────────
    // Called for every EXEC node an interpreted instance runs, with the
    // instance, the class key of the level the node lives in (asset path,
    // "level:<uuid>", "__game_instance__") and the node id. This is what the
    // editor's node highlighting listens to. Compiled instances run generated
    // C++ and never pass through here — they are not traced.
    //
    // The runtime calls this synchronously from inside execution, so the
    // listener must be cheap and must not call back into the runtime. Empty
    // (the default) costs one null check per node.
    using ExecListener = std::function<void(InstanceId instance, const std::string& classKey,
                                            size_t level, int nodeId)>;
    void setExecListener(ExecListener fn) { m_execListener = std::move(fn); }
    // The class key a LEVEL of an instance belongs to: the instance's own key
    // for the leaf, an ancestor's for the levels above it. "" for an unknown
    // id or a level outside the chain.
    std::string classKeyAtLevel(InstanceId id, size_t level) const;

    // ── Breakpoints (debugging) ──────────────────────────────────────────────
    // The interpreter asks this before every exec node it is about to run, and
    // for the entry node of a run: true = stop there. The editor answers it
    // from its breakpoint set; the runtime keeps no breakpoints of its own.
    // Called synchronously from inside execution, so the same rules as the
    // exec listener: cheap, and no calling back into the runtime. Empty (the
    // default) = nothing ever stops, at the cost of one null check per node.
    using BreakPredicate = std::function<bool(InstanceId instance, const std::string& classKey,
                                              size_t level, int nodeId)>;
    void setBreakPredicate(BreakPredicate fn) { m_breakPredicate = std::move(fn); }

    // A run that stopped: where, and whose. The run's captured state itself
    // (call frames with a function's locals, the exec-output cache) is behind
    // suspendedRun(), for a watch window.
    struct SuspendedSite
    {
        InstanceId  instance = 0;
        std::string classKey;
        size_t      level    = 0;
        int         nodeId   = 0;
    };
    // Told every time a run stops — from inside execution, same rules as the
    // predicate. This is how the editor learns to pause the world and show the
    // node; polling isSuspended() would tell it THAT, not WHICH.
    using SuspendListener = std::function<void(const SuspendedSite&)>;
    void setSuspendListener(SuspendListener fn) { m_suspendListener = std::move(fn); }

    // Is at least one run stopped at a breakpoint?
    bool isSuspended() const { return !m_suspended.empty(); }
    // Every stopped run, oldest first. The first one is what Step acts on.
    std::vector<SuspendedSite> suspendedSites() const;
    // The captured state of the index-th stopped run (null when out of range).
    // Valid until the next debugContinue/debugStep/debugAbort or instance
    // removal — read it, do not keep it.
    const SuspendedRun* suspendedRun(size_t index = 0) const;

    // Stop at the NEXT exec node any interpreted instance runs, once — a
    // "pause" that lands on a node instead of between frames. Disarms on the
    // hit (or with debugAbort); arm=false takes it back by hand, for the
    // editor's button when nothing comes — an armed pause left behind would
    // stop the first node of the NEXT play session.
    void debugBreakNext(bool arm = true) { m_breakNext = arm; }
    bool debugBreakNextArmed() const { return m_breakNext; }
    // Let every stopped run carry on where it stopped (oldest first). A run
    // that reaches another breakpoint stops again; the world around it is the
    // caller's to unpause.
    void debugContinue();
    // Carry on the FIRST stopped run only as far as its next exec node, and
    // stop there — into a called function, out to the caller's chain, wherever
    // the next node is. A run whose chain simply ends is over, like any other.
    void debugStep();
    // Drop every stopped run without running it (play stopped, project
    // switched). The instances stay; only the runs' remainders are lost.
    void debugAbort();

private:
    // An instance's handlers and functions by name, every level, LEAF FIRST —
    // the order levelHandlingEvent and levelWithFunction search in. Every
    // declaration is kept, not just the first, because the searches filter:
    // an element-bound Event does not answer for another element, and an
    // inherited call skips a base's private function for a public one further
    // up. Within a level, entries keep the graph's node order.
    struct DispatchIndex
    {
        struct Handler  { size_t level; int elem; };   // elem 0 = any element
        struct Function { size_t level; const Node* entry; };
        std::unordered_map<std::string, std::vector<Handler>>  events;
        std::unordered_map<std::string, std::vector<Function>> functions;
    };

    struct Inst
    {
        Inst() = default;
        // CompiledPtr (unique_ptr) makes this move-only; spell that out explicitly
        // to match Runtime's own explicit move-only declaration (see the class-level
        // comment above) rather than leaving it implicit.
        Inst(const Inst&)            = delete;
        Inst& operator=(const Inst&) = delete;
        Inst(Inst&&)                 = default;
        Inst& operator=(Inst&&)      = default;

        // The instance's graphs, ROOT FIRST: one per class in its inheritance
        // chain, with the class itself last. A class that derives from nothing —
        // which is every class that predates inheritance — has exactly one.
        //
        // Kept as separate levels rather than merged into one graph so a base
        // class stays a base class at run time: its private variables are not
        // shadowed by a derived name that happens to match, an override can
        // still reach the version it replaced, and a node id means something
        // only within its own level. `leaf()` is the class the instance IS, and
        // is what everything that used to read a single `graph` asks for.
        std::vector<Graph>                      levels;     // interpreted; empty for compiled
        CompiledPtr                             compiled;   // compiled backend (null = interpreted)
        HostBindings                            host;

        // The most-derived level — the class this instance actually is.
        Graph&       leaf()       { return levels.back(); }
        const Graph& leaf() const { return levels.back(); }
        bool         hasGraph() const { return !levels.empty(); }
        // Its index. Anything that builds a Context for the leaf graph needs
        // this rather than 0, or per-node state would be filed under the root.
        size_t       leafLevel() const { return levels.empty() ? 0 : levels.size() - 1; }
        // Which class this is (see ClassIdentity) and, for an Entity class, the
        // scene entity it owns. Held here rather than derived from `compiled`
        // so the interpreted and the compiled path answer instanceIsA through
        // exactly the same field.
        ClassIdentity                           cls;
        uint32_t                                ownedEntity = 0;
        // Pull on Construct: who created it (creatorOf), and what its pulls
        // did (pulledVariablesOf). Filled once, at registration.
        InstanceId                              creator = 0;
        std::vector<PullOutcome>                pulls;
        // Interpreted: the private variable store. Compiled: OVERFLOW store for
        // undeclared names only (Set on an undeclared name still creates an entry).
        std::unordered_map<std::string, Value>  vars;
        // Per-node state (DoOnce fired?, FlipFlop side) — persistent like vars
        // but never part of the variable store/public surface; cleared by
        // reseedVariables. Interpreted only (compiled classes keep members).
        //
        // ONE MAP PER LEVEL, and that is not tidiness: a node id is unique
        // within its own graph and nowhere else, so a base class and a derived
        // class both own a node 7. Sharing one map by id would have them share
        // one Do Once — the derived class's would arrive already fired.
        std::vector<std::unordered_map<int, Value>> nodeState;

        // The state map for one level, grown on demand so a level that never
        // runs a stateful node costs nothing.
        std::unordered_map<int, Value>& stateAt(size_t level)
        {
            if (nodeState.size() <= level) nodeState.resize(level + 1);
            return nodeState[level];
        }

        // ── Built on first use, kept for the instance's life ────────────────
        // Both are derived from `levels` alone, which is set once at
        // registration and never written again — so neither is ever stale.
        //
        // One Context per level (contextFor). Everything it captures is
        // (runtime, id, level) and every service is looked up at call time, so
        // the one built for the first fire answers exactly what a fresh one
        // would; building ~40 std::functions per event was the whole cost.
        // Shared rather than owned by the Runner: a nested Runner of the same
        // instance (an inherited call, a Call Function on Self) runs on the
        // same one, and a run that destroys its own instance must not lose the
        // Context under its feet. `contextsOf` is the Runtime that built them:
        // they capture its `this`, and a moved Runtime builds its own.
        std::vector<std::shared_ptr<const Context>> contexts;
        const Runtime*                              contextsOf = nullptr;
        // Which level answers an event or a function (dispatchOf): what the
        // leaf-first scan over every node of every level used to find on
        // every fire, including the far more common "nobody handles Tick".
        mutable std::unique_ptr<const DispatchIndex> dispatch;
    };
    // One scheduled Delay continuation (Runtime::update drives these).
    // `level` travels with it for the same reason nodeState is per level: the
    // node id alone does not say which graph to resume in.
    struct PendingResume { InstanceId id; size_t level; int node; float remaining;
                           bool realTime = false; };
    Inst*       find(InstanceId id);
    const Inst* find(InstanceId id) const;
    // The registrations behind add/addLevels/addCompiled. `pull` false is the
    // Game Instance's way in (setGameInstance*): it must not pull, and a check
    // inside pullOnConstruct could not tell — m_gameInstance is set only after
    // registration returns, and the old one is already gone by then.
    InstanceId registerLevels(std::vector<Graph> levels, HostBindings bindings,
                              ClassIdentity cls, bool pull);
    InstanceId registerCompiled(CompiledPtr inst, HostBindings bindings,
                                ClassIdentity cls, bool pull);
    // The engine phase between "defaults set" and the first event (§2.5).
    void pullOnConstruct(InstanceId id);
    // Who is creating right now: pushed by the Context's createObject /
    // createWidget / callApi around the synchronous service call, so the
    // registration it leads to can read the creator off the top. A stack, not
    // a slot, because creation nests — B's Construct, fired inside A's Create
    // Object, may create C, whose creator is B and not A.
    std::vector<InstanceId> m_creatorStack;
    struct CreatorScope
    {
        std::vector<InstanceId>& stack;
        CreatorScope(std::vector<InstanceId>& s, InstanceId id) : stack(s) { stack.push_back(id); }
        ~CreatorScope() { stack.pop_back(); }
        CreatorScope(const CreatorScope&) = delete;
        CreatorScope& operator=(const CreatorScope&) = delete;
    };
    // Pull warnings already printed, keyed "class|variable|reason": a HUD
    // spawned per enemy has one thing wrong with it, not one per enemy. Bind To
    // files its own under "bind|class|variable|reason".
    std::unordered_set<std::string> m_pullWarned;
    // The value a pull or a binding reads off `src`: its PUBLIC instance
    // variable `var` (the door Get (Ref) uses), and of that optionally one
    // struct `member` (formerNames followed). `src` must be alive.
    PullFailure readPullSource(InstanceId src, const std::string& var,
                               const std::string& member, Value& out) const;

    // ── Bind To (§3.1) ───────────────────────────────────────────────────────
    struct Binding
    {
        InstanceId  owner = 0;
        std::string name;                           // the bound (target) variable
        std::string src, var, member, cls, ref;     // the pull spec it extends
        std::string clsKey;                         // owner's class, for warnings
        InstanceId  boundTo = 0;                    // source at the last compare (0 = none)
        Value       sourceShadow;                   // source value then, after the member pick
        bool        haveShadow = false;
        PullFailure why = PullFailure::None;        // why it rests (None = bound / waiting)
    };
    // Registration order. A flat vector: the compare walks all of them every
    // frame, and remove() is the only thing that takes one out.
    std::vector<Binding> m_bindings;
    static constexpr int kMaxBindRounds = 8;
    // The owner's source instance for `b` right now, or 0 with the reason (None
    // and 0 together = a Ref source that holds null, which is no failure).
    InstanceId resolveBindSource(const Binding& b, PullFailure& why) const;

    // ── Notify on Change (§4.2) ──────────────────────────────────────────────
    // One watched variable: declared (Notify on Change) and/or subscribed by
    // scripts. Both share the shadow and the compare, nothing else.
    struct Watched
    {
        InstanceId  owner = 0;
        std::string name;
        bool        declared = false;       // Notify on Change: OnChanged_ + <Name>Changed
        std::vector<uint64_t> tokens;       // script subscriptions: onVariableChanged
        Value       shadow;
        bool        baselined = false;
    };
    std::vector<Watched> m_watched;
    static constexpr int kMaxChangeFires = 256;
    // The declared watches of a freshly registered instance (both backends).
    void watchDeclared(InstanceId id);
    Watched* findWatched(InstanceId owner, const std::string& name);
    // Phase 2 of exchangeState: one pass over m_watched. Returns how many fired.
    int reportChanges(int& budget);
    // "<name>Changed" to everyone bound to `owner`, typed per listener, direct.
    void dispatchChanged(InstanceId owner, const std::string& name, const Value& now);
    // Build a Context that routes variable access to the instance's private
    // store, property/show/hide to its host bindings, and the delegation hooks
    // (emit/bind/callExternal/self/gameInstance) back to the runtime.
    //
    // `level` is which of the instance's graphs the Runner about to use this
    // context is running. Everything keyed by NODE ID — per-node state and the
    // Delay continuations — needs it, because a node id only means something
    // inside its own graph.
    Context makeContext(InstanceId id, size_t level = 0);
    // The instance's Context for `level`, built by makeContext on first use
    // (see Inst::contexts). What every interpreted Runner runs on.
    std::shared_ptr<const Context> contextFor(Inst& i, InstanceId id, size_t level);
    // The instance's DispatchIndex, built on first use.
    const DispatchIndex& dispatchOf(const Inst& i) const;

    // ── dispatch across an instance's levels ─────────────────────────────────
    // Which level answers for a member, searched LEAF FIRST. That single rule
    // is the whole of "an override replaces the base": the derived class's
    // handler is found first and the search STOPS, so the base's never runs.
    // -1 = no level declares it, which is the ordinary case for most events.
    //
    // `elem` filters widget-element handlers (0 = any), the same rule
    // Runner::fireEvent applies within one graph.
    int levelHandlingEvent(const Inst& i, const std::string& event, int elem) const;
    // Functions searched the same way. `publicOnly` is what a call arriving
    // from ANOTHER level uses: a base class's private function is private to
    // that class, exactly as in C++.
    int levelWithFunction(const Inst& i, const std::string& fn, bool publicOnly) const;
    // Fire `event` on the one level that answers for it (no-op when none does).
    void runEventOnLevel(Inst& i, InstanceId id, const std::string& event,
                         int elem, const Value& arg);
    // Fire `event` on every listener bound to (owner, event). Bounded recursion.
    // The listener table is keyed by the interned id, not the name: dispatch
    // then costs an integer hash instead of a string one, and the engine's own
    // events intern theirs once into a static. `name` still travels along
    // because the LISTENER's own handler is still reached by name.
    void dispatchToListeners(InstanceId owner, EventId ev, const std::string& name,
                             const Value& arg);
    void dispatchToListeners(InstanceId owner, const std::string& name, const Value& arg);
    // "OnDestroyed" to everyone bound to `owner` (design §3.3). Unlike
    // dispatchToListeners it checks each listener's handler signature first —
    // no argument: fired without the payload; a struct of the payload's type:
    // fired with it; anything else: skipped with one warning per (listener
    // class, payload type) — and it runs the handler DIRECTLY, without the
    // trailing pass to the listener's own listeners that fireEvent adds: their
    // OnDestroyed means "the object I am bound to died", which this is not.
    void dispatchDestroyed(InstanceId owner, const Value& payload);
    // Warnings already printed by buildExtract / dispatchDestroyed, keyed like
    // m_pullWarned: one per class and cause, not one per instance.
    std::unordered_set<std::string> m_extractWarned;

    std::unordered_map<InstanceId, Inst> m_insts;
    // owner → event name → subscribed listener instances.
    std::unordered_map<InstanceId, std::unordered_map<EventId, std::vector<InstanceId>>> m_listeners;
    InstanceId m_next         = 1;
    InstanceId m_gameInstance = 0;
    // Element handles (see elementRef): slot i is handle kElementRefBit | (i+1).
    // shortcut: never shrinks, not even on clear() — a cleared table would let a
    // stale handle name some later element; it grows by one per (widget instance,
    // element) a graph actually asked for. Recycle with a generation tag if a
    // game ever spawns widgets by the hundred thousand.
    struct ElementSlot { InstanceId owner; int elem; };
    std::vector<ElementSlot> m_elementSlots;
    std::unordered_map<uint64_t, InstanceId> m_elementHandles;
    // The slot behind a handle, or null (not an element handle, or its owner is gone).
    const ElementSlot* elementSlot(InstanceId h) const;
    // Which classes have already had their "Create Widget without a Show
    // Widget" hint printed (see widgetCreatorsWithoutShow). Keyed by class, not
    // by instance: a class spawned two hundred times has one thing wrong with
    // it, not two hundred.
    std::unordered_set<std::string> m_unshownWidgetWarned;
    // The same instance as an object, when it is a compiled one. Kept beside the
    // id so generated code can reach the GameInstance without the map lookup
    // every other reference needs — it is the one target whose class is known at
    // generation time ("__game_instance__"). Null while none is set, or while
    // the one that is set runs interpreted; both are ordinary states, not
    // errors, so the generated fast path still checks.
    CompiledInstance* m_gameInstanceCompiled = nullptr;
    int        m_dispatchDepth = 0;   // guards cross-instance event recursion (depth)
    // Total listener fires per top-level event cascade. The depth guard bounds
    // RECURSION only — a bind cycle of re-emitting listeners branches the
    // dispatch tree exponentially (every fire spawns an emit-dispatch AND a
    // trailing dispatch), so total work needs its own cap. Reset when the
    // cascade unwinds to depth 0; exceeding it aborts the cascade with an error.
    static constexpr int kMaxDispatchFires = 256;
    int        m_dispatchFires = 0;
    // Pending Delay continuations (append order preserved on expiry).
    std::vector<PendingResume> m_pending;
    std::unordered_set<InstanceId> m_destructing; // ids mid-destroy (self-destruct guard)
    // Removed instances whose BODY (graphs / compiled object) must survive until
    // no runner can still be executing it — a graph destroying its own instance
    // mid-run is legal ("Destroy Widget on Get Self"). find() hides these, so
    // they are logically gone the moment remove() marks them; purgeDoomed()
    // frees them at the next safe point.
    std::unordered_set<InstanceId> m_doomed;
    void purgeDoomed();
    // Cross-runner call depth (Call Function (Ref) / inherited calls) — each
    // such edge builds a FRESH Runner whose own depth/step budgets restart, so
    // unbounded recursion needs a runtime-wide account or it becomes a native
    // stack overflow.
    static constexpr int kMaxCallDepth = 64;
    int m_callDepth = 0;
    Services   m_services;
    RpcRouteFn m_rpcRoute;
    // Contexts hold a POINTER to this (Context::onExecNode), so it lives here
    // for the runtime's lifetime and never moves — which also means every
    // Context built before setExecListener sees the listener afterwards, the
    // compiled instances' long-lived ones included (were they traced).
    ExecListener m_execListener;
    // Breakpoints: the host's predicate, wrapped once into the function the
    // Contexts point at (Context::breakAt) so the step/break-next arming is
    // folded in without every Context having to know about it; the landing
    // spot for a run the Runner suspends (Context::onSuspend); and the runs.
    BreakPredicate  m_breakPredicate;
    SuspendListener m_suspendListener;
    std::function<bool(uint32_t, const std::string&, size_t, int)> m_breakAt;
    std::function<void(SuspendedRun&&)>                            m_onSuspend;
    std::vector<SuspendedRun> m_suspended;
    bool m_breakNext = false;    // debugBreakNext: stop at the next node anywhere
    bool m_stepping  = false;    // inside debugStep: stop at the next node of THAT run
    void bindDebugHooks();
    // Rebuild a Runner for a stopped run and let it carry on. False when the
    // instance, its level or the node is gone — the run is then simply over.
    void resumeRun(SuspendedRun run);
};

} // namespace HorizonCode
