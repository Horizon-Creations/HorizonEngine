# Engine::Scripting — API inventory (Thema 360)

Scripting holds the bridge between engine and user logic: the HorizonCode variable watch (`HorizonCode`) and the lifecycle callbacks every object has (`Events`; all other events live in their own module). C++ is `Engine::Scripting::<Submodule>::fn`, Lua/Python `horizon.scripting.<submodule>.fn`.
Conventions used here: no `get` prefix (HC display names keep it), `Entity` instead of raw ints, the HorizonCode owner of a variable is an `Object` (an entity or the Game Instance, owner answer 100), `Scripting::gameInstance()` returns the Game Instance, hook names are lowerCamelCase `onX` in Lua and Python alike, and generated HorizonCode C++ (hc_codegen) emits calls to the new `Engine::` functions, so it reads like hand-written code, and everything that is host plumbing (tokens, registry, codegen helpers, timer tick) stays `HE::` internal and is not script-visible. "internal" rows keep working code but leave the public `Engine/` headers.

## HorizonCode

`Object` is the shared type of every HorizonCode object (on an entity or the Game Instance); an `Entity` converts to it implicitly and `Scripting::gameInstance()` returns the Game Instance. A null `Entity{}` no longer means Game Instance. Survivors: `watchVariable` (two overloads: with an explicit `subscriber` for scripts/HC, without for native modules, which use the single native token), `unwatchVariable`, `variable`. All watch/read variants from the registry, the C ABI and the host helpers merge into these.

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| hc.watch | `watch(entity: P::Int, target: P::Int, variable: P::String) -> ok: P::Bool (exec)` | Engine::Scripting::HorizonCode::watchVariable | `watchVariable(subscriber: Object, target: Object, variable: String) -> bool` | Watch Variable | rename (done, step 12) | Subscriber (Self default) hears `onChanged_<Var>`. `target` is an `Object`, pass `gameInstance()` for the Game Instance (owner answer 100). Returns false if subscriber is none, no instance, empty variable or watch fails. Same parameter order, `entity` renamed `subscriber`. |
| hc.unwatch | `unwatch(entity: P::Int, target: P::Int, variable: P::String) -> void (exec)` | Engine::Scripting::HorizonCode::unwatchVariable | `unwatchVariable(subscriber: Object, target: Object, variable: String) -> void` | Stop Watching Variable | rename (done, step 12) | No-op when not watching. |
| hc.getJson | `getJson(target: P::Int, variable: P::String) -> json: P::String (pure)` | Engine::Scripting::HorizonCode::variable | `variable(target: Object, name: String) -> Json` | Get Variable As JSON | rename (done, step 12) | Survivor of all variable-read rows. Json is empty/null when no class or variable not public. HC pin stays String (JSON text). Same JSON shape as the save document. |
| new:Scripting::gameInstance | - | Engine::Scripting::gameInstance | `gameInstance() -> Object` | Get Game Instance Object | new (owner) (done, step 12) | The Game Instance as an `Object`, to pass as `target` of `watchVariable`/`unwatchVariable`/`variable`. Replaces the null-`Entity{}` convention. |
| cpp:HE::api::hc::watchNative | `watchNative(Ctx&, int target, const std::string& variable) -> bool (exec)` | Engine::Scripting::HorizonCode::watchVariable | `watchVariable(target: Object, variable: String) -> bool` | n/a | merge | merge into Engine::Scripting::HorizonCode::watchVariable (overload without subscriber, native token). Duplicate proposal 1 of 2 for this id. Only caller was the removed C ABI. |
| cpp:HE::api::hc::unwatchNative | `unwatchNative(Ctx&, int target, const std::string& variable) -> void (exec)` | Engine::Scripting::HorizonCode::unwatchVariable | `unwatchVariable(target: Object, variable: String) -> void` | n/a | merge | merge into Engine::Scripting::HorizonCode::unwatchVariable (native overload). Duplicate proposal 1 of 2. |
| cpp:HE::api::hc::targetInstance | `targetInstance(Ctx&, int target) -> uint32_t (pure lookup)` | HE::Scripting::targetInstance (internal) | `targetInstance(target: Object) -> uint32 InstanceId` | n/a | internal | Maps target (`Object`, the Game Instance included) to a HorizonCode instance id. Not public API; test_hc_watch_bridge.cpp uses it. Duplicate proposal 1 of 2. |
| cpp:HE::api::hc::sourceEntity | `sourceEntity(const HorizonCode::Runtime& rt, uint32_t owner) -> uint32_t (pure lookup)` | HE::Scripting::sourceEntity (internal) | `sourceEntity(rt: Runtime, owner: uint32) -> Entity` | n/a | internal | Inverse of targetInstance, used by HcWatchEvents.h:41. Returns none for the Game Instance (the `Object` is not an entity). Duplicate proposal 1 of 2. |
| cabi:HeHcServices.watch | `watch(void* host, uint32_t target, const char* var) -> bool? (exec; calls hc::watchNative)` | Engine::Scripting::HorizonCode::watchVariable | `watchVariable(target: Object, variable: String) -> bool` | n/a | merge (done, item 13) | merge into Engine::Scripting::HorizonCode::watchVariable (native overload). C ABI removed. Change arrives via `Events` (IGameLogic::onHcVariableChanged equivalent). Duplicate proposal 1 of 2. |
| cabi:HeHcServices.unwatch | `unwatch(void* host, uint32_t target, const char* var) -> void (exec; hc::unwatchNative)` | Engine::Scripting::HorizonCode::unwatchVariable | `unwatchVariable(target: Object, variable: String) -> void` | n/a | merge (done, item 13) | merge into Engine::Scripting::HorizonCode::unwatchVariable. Duplicate proposal 1 of 2. |
| cpp:HE::api::hc::scriptToken | `scriptToken(entity: uint32_t) -> uint64_t (pure, inline)` | HE::Scripting::scriptToken (internal) | `scriptToken(entity: uint32) -> uint64` | n/a | internal | Token = (kind << 32) or entity. Family with nativeToken, isScriptToken, isNativeToken, tokenEntity, kScriptTokenKind=1, kNativeTokenKind=2 moves together to an engine-internal header. CellScripts.cpp:73 and GameApplication.cpp:2223 must be repointed. |
| cpp:HE::api::hc::watchNative | `watchNative(Ctx&, target: int, variable: const std::string&) -> bool (exec)` | Engine::Scripting::HorizonCode::watchVariable | `watchVariable(target: Object, variable: String) -> bool` | n/a | merge | merge into Engine::Scripting::HorizonCode::watchVariable (native overload). Duplicate proposal 2 of 2. |
| cpp:HE::api::hc::unwatchNative | `unwatchNative(Ctx&, target: int, variable: const std::string&) -> void (exec)` | Engine::Scripting::HorizonCode::unwatchVariable | `unwatchVariable(target: Object, variable: String) -> void` | n/a | merge | merge into Engine::Scripting::HorizonCode::unwatchVariable. Duplicate proposal 2 of 2. |
| cpp:HE::api::hc::targetInstance | `targetInstance(Ctx&, target: int) -> uint32_t (pure)` | HE::Scripting::targetInstance (internal) | `targetInstance(target: Object) -> uint32 InstanceId` | n/a | internal | Duplicate proposal 2 of 2. Same as above. |
| cpp:HE::api::hc::sourceEntity | `sourceEntity(rt: const HorizonCode::Runtime&, owner: uint32_t) -> uint32_t (pure)` | HE::Scripting::sourceEntity (internal) | `sourceEntity(rt: Runtime, owner: uint32) -> Entity` | n/a | internal | Duplicate proposal 2 of 2. Same as above. |
| cpp:HE::api::registry | `registry() -> const std::vector<ApiFn>&` | HE::Scripting::registry (internal) | internal; table re-keyed to `Engine::<Module>::<Submodule>::fn` ids | n/a | internal | Registry infrastructure (ApiFn, ApiParam, CppForm, toFuncParam) is not user API. Group becomes Module.Submodule; `cppCall` strings and the HC display-name map are rewritten. |
| cpp:HE::api::find | `find(id: const std::string&) -> const ApiFn*` | HE::Scripting::find (internal) | internal | n/a | internal | Lookup by new ids. |
| cpp:HE::api::isScriptGroup | `isScriptGroup(group: std::string_view) -> bool` | HE::Scripting::isScriptGroup (internal) | internal | n/a | internal | Must become module/submodule aware (`horizon.<module>.<submodule>.fn`). Lua and Python keep ONE shared list. |
| cpp:HE::api::groupAllowed | `groupAllowed(apiId: std::string_view, allowed: const std::vector<const char*>&) -> bool` | HE::Scripting::groupAllowed (internal) | internal | n/a | internal | Splits at first '.', must compare Module or Module.Submodule; restricted-class lists (e.g. player) need remapping. |
| cpp:HE::api::entityOrSelf | `entityOrSelf(c: Ctx&, e: Entity, row: const char*) -> Entity` | HE::Scripting::entityOrSelf (internal) | internal | n/a | internal | Self-default rule for generated C++. |
| cpp:HE::api::widgetOrSelf | `widgetOrSelf(c: Ctx&, widget: uint32_t, row: const char*) -> uint32_t` | HE::Scripting::widgetOrSelf (internal) | internal; `widget` becomes the `Widget` handle | n/a | internal | Widget ref is uint32 today. |
| cpp:HE::api::designTimeAllows | `designTimeAllows(apiId: const std::string&) -> bool` | HE::Scripting::designTimeAllows (internal) | internal | n/a | internal | ALLOW-list: Core::Math/String/Json/DateTime pure rows plus UI::Widget isDesignTime and childRef; re-key to new ids. |
| cpp:HE::api::designTimeCallApi | `designTimeCallApi(widgets: WidgetManager*, refused: std::vector<std::string>*) -> std::function<...>` | HE::Scripting::designTimeCallApi (internal) | internal | n/a | internal | Refused list holds api ids, so ids shown to users change with the rename. |
| lua:enums | `horizon.enums[<Name>][<Entry>] = int (generated from HE::TypeRegistry::enums())` | Engine::Scripting::HorizonCode::enums | `enums: table<TypeName, table<EntryName, int>>` (script-only, generated) | n/a | keep (done, step 12; Python too) | User-defined HorizonCode enums reach Lua as ints. Engine enums live in per-module tables mirroring the C++ path, e.g. `horizon.rendering.dlss.upscaling.DLSSUpscalingMode` (one flat table would collide since enum names repeat per technology); user-defined enums stay here. |
| lua:structs | `horizon.structs[<Name>]() -> table with __type + fields (generated)` | Engine::Scripting::HorizonCode::structs | `structs: table<TypeName, () -> struct table>` (script-only, generated) | n/a | keep (done, step 12; Python too) | Defaults from TypeRegistry::makeDefaultValue; maps carry a `__keys` order sidecar; Vec2/Color are arrays, Transform is {pos,rot,scl}. |
| cabi:HeHcServices.watch | `watch(host, uint32_t target, const char* var) -> bool (exec; target 0 = Game Instance; one subscription per (target,var))` | Engine::Scripting::HorizonCode::watchVariable | `watchVariable(target: Object, variable: String) -> bool` | n/a | merge (done, item 13) | merge into Engine::Scripting::HorizonCode::watchVariable. Duplicate proposal 2 of 2. Rename `watch` -> `watchVariable` for consistency with the HC node. |
| cabi:HeHcServices.unwatch | `unwatch(host, uint32_t target, const char* var) -> void (exec)` | Engine::Scripting::HorizonCode::unwatchVariable | `unwatchVariable(target: Object, variable: String) -> void` | n/a | merge (done, item 13) | merge into Engine::Scripting::HorizonCode::unwatchVariable. Duplicate proposal 2 of 2. |
| cabi:HeHcServices.valueJson | `valueJson(host, uint32_t target, const char* var, char* buf, int cap) -> int (pure, two-call, 0 = unreadable)` | Engine::Scripting::HorizonCode::variable | `variable(target: Object, name: String) -> Json` | n/a | merge (done, item 13) | merge into Engine::Scripting::HorizonCode::variable. Two-call buffer protocol disappears; null Json replaces length 0. |
| cabi:he::hc::available | `available() -> bool` | n/a | removed | n/a | remove (done, item 13) | C ABI availability probe has no meaning without the ABI table. |
| cabi:he::hc::watch | `watch(target: uint32_t, var: const std::string&) -> bool` | Engine::Scripting::HorizonCode::watchVariable | `watchVariable(target: Object, variable: String) -> bool` | n/a | merge (done, item 13) | merge into Engine::Scripting::HorizonCode::watchVariable (native overload). |
| cabi:he::hc::unwatch | `unwatch(target: uint32_t, var: const std::string&) -> void` | Engine::Scripting::HorizonCode::unwatchVariable | `unwatchVariable(target: Object, variable: String) -> void` | n/a | merge (done, item 13) | merge into Engine::Scripting::HorizonCode::unwatchVariable. |
| cabi:he::hc::valueJson | `valueJson(target: uint32_t, var: const std::string&) -> std::string ("" unreadable)` | Engine::Scripting::HorizonCode::variable | `variable(target: Object, name: String) -> Json` | n/a | merge (done, item 13) | merge into Engine::Scripting::HorizonCode::variable. |
| cpp:HE::api::Scope | `class Scope { Scope(const HorizonCode::Context&); Scope(const Ctx&); ~Scope(); Ctx& ctx(); operator Ctx&(); }` | Engine::Scripting::HorizonCode::Scope | `class Scope { explicit Scope(const HorizonCode::Context& hc); ~Scope(); }` | n/a | rename | RAII, pushes the Runtime creator. Engine functions are ctx-free (thread-local current context set by Scope), so hand-written and generated code needs no Ctx. Drop the `Ctx` constructor/accessors from the public header. Update header doc wording that mentions HE::api. |
| cpp:HE::api::Scope::ctx | `Ctx& ctx() -> Ctx&` | HE::Scripting::Scope::ctx (internal) | internal | n/a | internal | Only needed in the Ctx-first variant; not in the public header when functions are ctx-free. |
| cpp:HE::api::Scope::operator Ctx& | `operator Ctx&() -> Ctx&` | HE::Scripting::Scope::ctx (internal) | internal | n/a | merge | merge into Engine::Scripting::HorizonCode::Scope::ctx (implicit conversion duplicates ctx()). |
| cpp:HE::api::pin::Of | `template <PinType P> struct Of { using type }` (Float->float, Double->double, Bool->bool, Int->int, Enum->int, String->std::string, Vec2->glm::vec2, Vec3->glm::vec3, Vec4->hc::Vec4, Color->glm::vec4, Ref->uint32_t, Transform->hc::Transform, Struct->Value) | Engine::Scripting::HorizonCode::Pin::Of | `template <PinType P> struct Pin::Of` | n/a | rename | Codegen-internal (hc_codegen emits `Engine::` calls and these helpers): put in a detail header `Engine/Scripting/HorizonCodeCodegen.h`. Name stays `Of` (proposal "PinCpp" dropped, the namespace carries it). Engine-typed mapping once types exist: Ref -> Entity/Widget/Asset<T>, Enum -> the specific engine enum, Color -> Color. |
| cpp:HE::api::pin::type | `template <PinType P> using type = typename Of<P>::type` | Engine::Scripting::HorizonCode::Pin::Of | `Pin::Type<P>` alias | n/a | merge | merge into Engine::Scripting::HorizonCode::Pin::Of (alias `Pin::Type<P>` kept in the same header). |
| cpp:HE::api::pin::toPin | `template <PinType P, typename X> type<P> toPin(const X& x)` | Engine::Scripting::HorizonCode::Pin::toPin | `template <PinType P, typename X> Pin::Type<P> toPin(const X& x)` | n/a | rename | Codegen-internal. Survivor of the as*/toPin family. vec3->vec4 alpha 1 for Color. Entity->Int becomes explicit `Entity::id()`. |
| cpp:HE::api::pin::toPinArray | `template <PinType P, typename X> std::vector<type<P>> toPinArray(const std::vector<X>& xs)` | Engine::Scripting::HorizonCode::Pin::toPinArray | `template <PinType P, typename X> std::vector<Pin::Type<P>> toPinArray(const std::vector<X>& xs)` | n/a | rename | Codegen-internal; element-wise toPin. |
| cpp:HE::api::pin::asFloat | `template <typename X> float asFloat(const X& x)` | Engine::Scripting::HorizonCode::Pin::toPin | `toPin<PinType::Float>` | n/a | merge | merge into Engine::Scripting::HorizonCode::Pin::toPin. Emitter writes `toPin<PinType::X>` directly. |
| cpp:HE::api::pin::asInt | `asInt(const X&) -> int; asInt(const std::vector<X>&) -> std::vector<int>` | Engine::Scripting::HorizonCode::Pin::toPin | `toPin<PinType::Int>` / `toPinArray<PinType::Int>` | n/a | merge | merge into Engine::Scripting::HorizonCode::Pin::toPin. |
| cpp:HE::api::pin::asRef | `asRef(const X&) -> uint32_t; asRef(const std::vector<X>&)` | Engine::Scripting::HorizonCode::Pin::toPin | `toPin<PinType::Ref>` / `toPinArray<PinType::Ref>` | n/a | merge | merge into Engine::Scripting::HorizonCode::Pin::toPin. |
| cpp:HE::api::pin::asColor | `asColor(const X&) -> glm::vec4; asColor(const std::vector<X>&)` | Engine::Scripting::HorizonCode::Pin::toPin | `toPin<PinType::Color>` / `toPinArray<PinType::Color>` | n/a | merge | merge into Engine::Scripting::HorizonCode::Pin::toPin. RGB->RGBA alpha 1 moves into the engine Color constructor. |
| cpp:HE::api::pin::asVec4 | `asVec4(const X&) -> hc::Vec4; asVec4(const std::vector<X>&)` | Engine::Scripting::HorizonCode::Pin::toPin | `toPin<PinType::Vec4>` / `toPinArray<PinType::Vec4>` | n/a | merge | merge into Engine::Scripting::HorizonCode::Pin::toPin. |

## Events

`Scripting::Events` keeps only the lifecycle hooks every object has: `onConstruct`, `onDestruct`, `onBeginPlay`, `onTick`, plus the `Behavior` base class. All other events live in the module they come from (owner answer "Where events live"). The rows below keep the old Python/Lua/C ABI hooks for traceability; their New path already names the owning module, and rows that merge into an event point at it. Hooks are optional callbacks the engine invokes on a Lua/Python `Behavior`, a native module (native classes derive from the engine classes and override them) or a HorizonCode graph; Python hooks drop snake_case and match the Lua and HC spelling (`onX`).

| Event | Module |
|---|---|
| onPlayerJoined, onPlayerLeft, onConnected, onDisconnected, onSessionStarted, onSessionEnded, onLanSessionsChanged | Engine::Net::Session |
| onHttpResponse | Engine::Net::Http |
| onCheatDetected | Engine::Net::AntiCheat |
| onRep_`<name>` | Engine::Net::Replication |
| onBeginOverlap, onEndOverlap, onCollisionEnter, onCollisionExit | Engine::Physics::Body |
| onJointBroken | Engine::Physics::Joint |
| onAnimationNotify, onAnimationNotifyBegin, onAnimationNotifyEnd | Engine::Animation::Animator |
| onInputPressed, onInputReleased, onInputAxis, onInputAxis2D | Engine::Input::Actions |
| onTimer | Engine::Core::Timer |
| onChanged_`<name>` | Engine::Scripting::HorizonCode |
| onClick, onHoverEnter, onHoverExit (entity UI) | Engine::UI::Hud |
| widget events (onClicked, onHovered...) | Engine::UI::Widget |
| onLevelLoaded, onLevelUnloaded | Engine::World::Level |
| onFileChanged | Engine::Storage::FileSystem |
| app, window, menu, tray events | Engine::Platform::{App,Window,Menu,Tray} |

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| cpp:HE::api::fillSaveServices | `fillSaveServices(out: HeSaveServices&, binding: GameServicesBinding*) -> void` (and fillPhysics/Input/Content/AntiCheat/Net/HcServices) | n/a | removed | n/a | remove | C ABI service tables and GameServicesBinding removed. Native GameLogic libraries link against the engine libraries and call the exported `Engine::` functions directly (owner decision, variant a); a game library is rebuilt with each engine update. Keep the "resolve per call, never hold a raw pointer" lifetime rule in the new internal binding. |
| python:_engineCall | `_engineCall(id: str, *args) -> scalar or tuple or None` | n/a | internal dispatcher | n/a | remove | Replaced by generated per-function bindings to `Engine::<Module>::<Submodule>::fn`. |
| python:on_start | `on_start(self) -> None` | Engine::Scripting::Events::onBeginPlay | `onBeginPlay() -> void` | BeginPlay | merge (done, step 12) | merge into Engine::Scripting::Events::onBeginPlay. Lua uses the same name (one name per hook in every language). |
| python:on_update | `on_update(self, dt: float)` | Engine::Scripting::Events::onTick | `onTick(deltaTime: float) -> void` | Tick | merge (done, step 12) | merge into Engine::Scripting::Events::onTick (duplicates the engine Tick event). Lua uses the same name (one name per hook in every language). |
| python:on_collision_enter | `on_collision_enter(self, other: int)` | Engine::Physics::Body::onCollisionEnter | `onCollisionEnter(other: Entity) -> void` | OnHit | merge | HC OnHit merged into this hook (owner answer 104, checked that both fire at the same moment). (lives in Physics::Body). |
| python:on_collision_exit | `on_collision_exit(self, other: int)` | Engine::Physics::Body::onCollisionExit | `onCollisionExit(other: Entity) -> void` | OnHitEnd | merge | HC OnHitEnd merged into this hook (owner answer 104). (lives in Physics::Body). |
| python:on_begin_overlap | `on_begin_overlap(self, other: int)` | Engine::Physics::Body::onBeginOverlap | `onBeginOverlap(other: Entity) -> void` | OnBeginOverlap | rename | (lives in Physics::Body). |
| python:on_end_overlap | `on_end_overlap(self, other: int)` | Engine::Physics::Body::onEndOverlap | `onEndOverlap(other: Entity) -> void` | OnEndOverlap | rename | (lives in Physics::Body). |
| python:on_animation_notify | `on_animation_notify(self, name: str)` | Engine::Animation::Animator::onAnimationNotify | `onAnimationNotify(name: String) -> void` | OnAnimationNotify | rename | Name is a free-form user notify, stays String. (lives in Animation::Animator). |
| python:on_animation_notify_begin | `on_animation_notify_begin(self, name: str)` | Engine::Animation::Animator::onAnimationNotifyBegin | `onAnimationNotifyBegin(name: String) -> void` | OnAnimationNotifyBegin | rename | (lives in Animation::Animator). |
| python:on_animation_notify_end | `on_animation_notify_end(self, name: str)` | Engine::Animation::Animator::onAnimationNotifyEnd | `onAnimationNotifyEnd(name: String) -> void` | OnAnimationNotifyEnd | rename | (lives in Animation::Animator). |
| python:on_input_pressed | `on_input_pressed(self, action: str)` | Engine::Input::Actions::onInputPressed | `onInputPressed(action: String) -> void` | n/a | rename | Action names are project-defined (Input::Actions), so String, not an enum. (lives in Input::Actions). |
| python:on_input_released | `on_input_released(self, action: str)` | Engine::Input::Actions::onInputReleased | `onInputReleased(action: String) -> void` | n/a | rename | (lives in Input::Actions). |
| python:on_input_axis | `on_input_axis(self, action: str, value: float)` | Engine::Input::Actions::onInputAxis | `onInputAxis(action: String, value: float) -> void` | n/a | rename | (lives in Input::Actions). |
| python:on_input_axis2d | `on_input_axis2d(self, action: str, x: float, y: float)` | Engine::Input::Actions::onInputAxis2D | `onInputAxis2D(action: String, value: Vec2) -> void` | n/a | rename | Two floats collapse into Vec2 (typed-parameter rule). Breaking for existing scripts, accepted. (lives in Input::Actions). |
| python:on_timer | `on_timer(self, handle: int)` | Engine::Core::Timer::onTimer | `onTimer(handle: TimerHandle) -> void` | OnTimer | rename | TimerHandle is the handle type of Core::Timer (name to be fixed by the Core inventory). (lives in Core::Timer). |
| python:on_cheat_detected | `on_cheat_detected(self, reportId: int)` | Engine::Net::AntiCheat::onCheatDetected | `onCheatDetected(report: AntiCheatReport) -> void` | OnCheatDetected | rename | AntiCheatReport is the `Engine::Net::AntiCheat` handle (replaces the reportId int; named as in Net.md). Hook kept here for one hook surface. (lives in Net::AntiCheat). |
| python:on_player_joined | `on_player_joined(self, arg: int)` | Engine::Net::Session::onPlayerJoined | `onPlayerJoined(player: Player) -> void` | OnPlayerJoined | rename | `Player` (Gameplay) is the player type, a remote player on the host is one too. All six net hooks go through callOnNetEvent. (lives in Net::Session). |
| python:on_player_left | `on_player_left(self, arg: int)` | Engine::Net::Session::onPlayerLeft | `onPlayerLeft(player: Player) -> void` | OnPlayerLeft | rename | (lives in Net::Session). |
| python:on_connected | `on_connected(self)` | Engine::Net::Session::onConnected | `onConnected() -> void` | OnConnected | rename | (lives in Net::Session). |
| python:on_disconnected | `on_disconnected(self, arg: int)` | Engine::Net::Session::onDisconnected | `onDisconnected(reason: DisconnectReason) -> void` | OnDisconnected | rename | DisconnectReason is `Engine::Net::Session::DisconnectReason`, see New enums. (lives in Net::Session). |
| python:on_session_started | `on_session_started(self)` | Engine::Net::Session::onSessionStarted | `onSessionStarted() -> void` | OnSessionStarted | rename | (lives in Net::Session). |
| python:on_session_ended | `on_session_ended(self)` | Engine::Net::Session::onSessionEnded | `onSessionEnded() -> void` | OnSessionEnded | rename | (lives in Net::Session). |
| python:on_rep_`<name>` | `on_rep_<varName>(self, oldValue: Value)` | Engine::Net::Replication::onRep_`<name>` | `onRep_<name>(oldValue: Value) -> void` | n/a | rename | Dynamic per-variable hook (naming convention, not an enum). Must match the Lua twin; variable name used verbatim. Owned conceptually by Net::Replication. (lives in Net::Replication). |
| python:on_changed_`<name>` | `on_changed_<varName>(self, source: int, old: Value, new: Value)` | Engine::Scripting::HorizonCode::onChanged_`<name>` | `onChanged_<name>(source: Entity, oldValue: Value, newValue: Value) -> void` | n/a | rename (done, step 12) | Delivered by `HorizonCode::watchVariable`. Matches Lua `onChanged_<Var>`. |
| python:on_click | `on_click(self)` | Engine::UI::Hud::onClick | `onClick() -> void` | n/a | rename (done, step 12) | Old entity UI (UI::Hud) event; lives in UI::Hud. (lives in UI::Hud). |
| python:on_hover_enter | `on_hover_enter(self)` | Engine::UI::Hud::onHoverEnter | `onHoverEnter() -> void` | n/a | rename (done, step 12) | Entity UI hover event (UI::Hud). The in-game widget events keep their own `Widget::onHoverEnter` (UI.md). (lives in UI::Hud). |
| python:on_hover_exit | `on_hover_exit(self)` | Engine::UI::Hud::onHoverExit | `onHoverExit() -> void` | n/a | rename (done, step 12) | Entity UI hover event (UI::Hud). The in-game widget events keep their own `Widget::onHoverExit` (UI.md). (lives in UI::Hud). |
| python:Behavior | `class horizon.Behavior: entity_id = 0` | Engine::Scripting::Events::Behavior | `class Behavior { entity: Entity }` | n/a | rename (done, step 12) | Prelude-defined base class, exactly one subclass per script. Attribute `entity_id` becomes `entity`. |
| cabi:HeEngineServices | `struct HeEngineServices {abiVersion; save; physics; input; content; anticheat; net; hc}` plus HE_IMPLEMENT_ENGINE_SERVICES, HE_SetEngineServices, he::detail accessors | n/a | removed | n/a | remove (done, item 13) | Whole injection mechanism and ABI version macros go (GameLogic links the engine instead, see the fillSaveServices row). he::Vec3/Vec2 become Engine Vec3/Vec2, he::AssetId becomes `Engine::Content::AssetId` (keep valid() and ==), HeRaycastHit becomes `Engine::Physics::Query::RaycastHit`. |
| event:Construct | `onConstruct() -> exec, elem=false` | Engine::Scripting::Events::onConstruct | `onConstruct() -> void` | Construct | keep | Object/widget created; on class Object, so generic. |
| event:Destruct | `onDestruct() -> exec, elem=false` | Engine::Scripting::Events::onDestruct | `onDestruct() -> void` | Destruct | keep | |
| event:Tick | `onTick(Float) -> float payload, elem=false` | Engine::Scripting::Events::onTick | `onTick(deltaTime: float) -> void` | Tick | keep | Payload named `deltaTime`. Survivor for Python on_update. |
| event:BeginPlay | `onBeginPlay() -> exec, elem=false` | Engine::Scripting::Events::onBeginPlay | `onBeginPlay() -> void` | BeginPlay | keep | Survivor for Python on_start. |

## Moved to other modules

Host-internal timer tick, belongs to Core::Timer and stays `HE::` internal (not script-visible).

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| cpp:HE::api::timer::poll | `poll(double dtSeconds) -> void (exec; host-only)` | HE::Core::Timer::pollTimers (internal) | `pollTimers(dt: float) -> void` | n/a | internal | Called only by TimerSystem.h:39. Ignores dt <= 0 and NaN. |
| cpp:HE::api::timer::takeFired | `takeFired(int& handle) -> bool (exec; host-only)` | HE::Core::Timer::takeFired (internal) | `takeFired() -> optional<TimerHandle>` | n/a | internal | Drain loop in TimerSystem.h:41 dispatches `Core::Timer::onTimer`. Out-param replaced by optional. |

## New enums

- `DisconnectReason` (`Engine::Net::Session`, defined by the Net inventory, used by `Net::Session::onDisconnected`): Leave, Timeout, Kicked, Rejected, VersionMismatch, WrongProject (0..5).
- No Scripting-owned enum. New type owned here: `Object` (shared HorizonCode owner type, owner answer 100). New types referenced: `Entity`, `Vec2`, `Value`, `Json`, `TimerHandle` (Core::Timer), `Player` (Gameplay) and `AntiCheatReport` (Net), all owned by their modules.

## Level events and events owned by other modules

- `onLevelLoaded` / `onLevelUnloaded` (and any hook that names a level) keep "Level"; no hook here says "scene". They are owned by World::Level and are not Scripting rows.
- Polling became events (owner decision 4). The new events live in their own modules, not in `Scripting::Events`: `onJointBroken` in `Engine::Physics::Joint` (replaces `pollBroken`), `onEnterWater` / `onLeaveWater` in `Engine::World::Water` (replace `pollImmersion`).
- The only poll in this file is `timer::poll` (row above). It is the host-internal timer tick, not script API, and its result already reaches scripts as `Core::Timer::onTimer`; no new event needed.

## Handles (member functions)

Free functions stay; methods are the second door in.

- Object (shared by entities and the Game Instance): `object.variable(name)` <= `HorizonCode::variable(object, name)`; `Entity` converts to `Object` implicitly, so `entity.variable(name)` works too.
- Object (Entity, widgets, the Game Instance convert): `subscriber.watchVariable(target, variable)` <= `HorizonCode::watchVariable(subscriber, target, variable)`; `subscriber.unwatchVariable(target, variable)` <= `unwatchVariable(subscriber, target, variable)`; `target.variable(name)` <= `HorizonCode::variable(target, name)`. `target` is an `Object` argument of the watch methods, so it can be the Game Instance (`gameInstance()`).
- Widget: `widgetOrSelf` is internal, so no public Scripting function takes a Widget first; nothing to add here.

### Additions the examples need (owner: add them)

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| new:Engine::Scripting::Object::as | - | Engine::Scripting::Object::as | template <class T> as() -> T&   (C++)   |   as(Class) -> instance or None   (Python/Lua) | Cast Object To Class | new (owner) (done, step 12) | Casts an `Object` to the script/native class it is an instance of (`Scripting::gameInstance().as<MyGameInstance>()`). C++: checked, returns null/throws when the instance is of another class. Python and Lua need no cast: the `Object` already is the instance (a Python object, a Lua table), so `gi.addScore(10)` works directly; `as(Class)` exists only as an `isinstance` check that returns None on mismatch. HorizonCode: the existing "Cast to <Class>" node. NEEDS ENGINE WORK: C++ needs the class-authoring support (native classes deriving from engine classes, see Classes); the runtime lookup is `targetInstance` (Scripting row above). |

## Classes

Classes native C++, Python, Lua and HorizonCode code derive from (owner decision "Native classes"). Lifecycle events come from `Scripting::Events`; other events from their own modules.

- `Engine::Scripting::GameInstance`: one per game, lives across levels, reached with `Scripting::gameInstance()`. Overridable: `onConstruct`, `onDestruct`, `onBeginPlay`, `onTick`, plus `Net::Session` events (`onPlayerJoined(player: Player)`, `onPlayerLeft`, `onConnected`, `onDisconnected`, `onSessionStarted`, `onSessionEnded`, `onLanSessionsChanged`), `Net::Http::onHttpResponse`, `World::Level::onLevelLoaded` / `onLevelUnloaded`, `Core::Timer::onTimer`. NEEDS ENGINE WORK for the native-class base: today native code has only the global `IGameLogic` hooks.
- `Engine::Scripting::Events::Behavior`: base of an entity script (`entity: Entity`); Python/Lua base classes `Engine.Scripting.Behavior` are the same type.

## Lua/Python handler arguments (step 12; tested)

- `onBeginPlay(self)` / `onTick(self, dt)` in both languages (were Lua `onStart`/`onUpdate`, Python `on_start`/`on_update`). `self.entity` is an `Engine.Entity` (was `entityId` / `entity_id`); Python's base is `Engine.Scripting.Behavior` (`horizon.Behavior` is the same class until queue item 13).
- `onChanged_<Var>(self, source, old, new)` in both (Python was `on_changed_`): `source` an `Engine.Entity` (0 = the Game Instance), `old`/`new` plain values; `Engine.Core.Value.number/string/boolean(v, fallback)` read them as C++'s `Engine::Core::Value` does.
- Entity UI: `onClick/onHoverEnter/onHoverExit(self)` in both (Python was `on_click`/`on_hover_*`).
- Object pins take an `Engine.Object` (Player, Widget, Game Instance) or an `Engine.Entity` (its object; a script-only entity stays the subscriber). `Scripting.HorizonCode.variable` answers an `Engine.Json` (Lua table with `.text`, Python `str` subclass). Python spells `Object.as` as `obj.as_(cls)` (keyword); C++ `obj.as<T>()` / `obj.as(cls)`.
- Native classes: `Scripting::Object::onVariableChanged(source, variable, old, new)` when the object itself is the subscriber (`kNativeClassAbi` 6).

Tests: `test_hc_watch_bridge.cpp`, `test_engine_api_modules.cpp` ("Engine::Scripting"), `test_python_scripting.cpp`, `test_engine_native_classes.cpp`.

## Open questions for the owner

1. **Where do events live?** Decided by the owner: every event lives in its module, `Scripting::Events` keeps only the lifecycle hooks. Closed.

Decided (no question left): `Object` type and `gameInstance()` (answer 100); duplicate events merged (answer 104); ctx-free `Engine::` functions; per-module Lua enum tables; Lua uses the same hook names as Python (`onBeginPlay`, `onTick`); hook argument types follow the Net and Core inventories; `onRep_<name>` / `onChanged_<name>` keep their underscore as the one exception to lowerCamelCase.
