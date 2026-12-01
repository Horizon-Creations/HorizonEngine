# Engine::Animation — API inventory (Thema 360)

Module `Engine::Animation` holds skeletal/state-machine animation (`Animator`) and cutscene playback (`Sequence`). C++ `Engine::Animation::<Submodule>::fn`, header `<Engine/Animation/<Submodule>.h>`, Lua/Python `horizon.animation.<submodule>.fn`. All entity parameters are typed `Entity` (raw handle, 0 = none); `Ctx&` disappears. Tolerance contract is kept: unknown entity/layer/param is a silent neutral result (getters 0 / "" / false, setters no-op).

## Animator

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| animator.setParam | setParam(entity: P::Int, name: P::String, value: P::Float) -> void, exec | Engine::Animation::Animator::setParam | setParam(entity: Entity, name: String, value: float) -> void | Set Animator Param | keep | Params are float-only (bool/trigger carried as float). Undeclared name creates a parameter (typo is inert). Name is controller-authored, so String, no enum. |
| animator.getParam | getParam(entity: P::Int, name: P::String) -> value: P::Float, pure | Engine::Animation::Animator::param | param(entity: Entity, name: String) -> float | Get Animator Param | rename | Drops get prefix (proposal name `param` kept; the old action "keep" was inconsistent with the rename). Returns 0 for unknown name or no animator. |
| animator.getState | getState(entity: P::Int) -> state: P::String, pure | Engine::Animation::Animator::state | state(entity: Entity) -> String | Get Animator State | rename | Drops get prefix. Empty string without state machine. State names are per-controller, no enum. |
| animator.notifiesOf | notifiesOf(clipPath: P::String) -> names: P::String[], pure | Engine::Animation::Animator::notifiesOf | notifiesOf(clip: Asset<AnimationClip>) -> String[] | Get Clip Notifies | keep | Only row keyed by asset instead of entity. Side effect today: loads the asset if not resident. Authoring order, duplicates kept. |
| animator.setLayerWeight | setLayerWeight(entity: P::Int, layer: P::String, weight: P::Float) -> void, exec | Engine::Animation::Animator::setLayerWeight | setLayerWeight(entity: Entity, layer: String, weight: float) -> void | Set Layer Weight | keep | Weight clamped to [0,1]. Layer by name on purpose (index shifts on reorder); first match wins for repeated names. |
| animator.getLayerWeight | getLayerWeight(entity: P::Int, layer: P::String) -> weight: P::Float, pure | Engine::Animation::Animator::layerWeight | layerWeight(entity: Entity, layer: String) -> float | Get Layer Weight | rename | Drops get prefix. 0 for unknown layer or no layer component. |
| animator.playLayer | playLayer(entity: P::Int, layer: P::String) -> void, exec | Engine::Animation::Animator::playLayer | playLayer(entity: Entity, layer: String) -> void | Play Layer | keep | Restarts the layer playhead at 0 (frame-0 notifies fire); weight untouched. |
| animator.layerNames | layerNames(entity: P::Int) -> names: P::String[], pure | Engine::Animation::Animator::layerNames | layerNames(entity: Entity) -> String[] | Get Layer Names | keep | Stacking order. |
| event:OnAnimationNotify | onAnimationNotify(String) -> string payload, elem=false | Engine::Animation::Animator::onAnimationNotify | onAnimationNotify(name: String) -> void | On Animation Notify | keep | Engine event (hook). Instant clip notify reached by the playhead. Name artist-authored, stays String. Also fires for "SequenceFinished". |
| event:OnAnimationNotifyBegin | onAnimationNotifyBegin(String) -> string payload, elem=false | Engine::Animation::Animator::onAnimationNotifyBegin | onAnimationNotifyBegin(name: String) -> void | On Animation Notify Begin | keep | Engine event. Windowed notify opened. Three events kept by design. |
| event:OnAnimationNotifyEnd | onAnimationNotifyEnd(String) -> string payload, elem=false | Engine::Animation::Animator::onAnimationNotifyEnd | onAnimationNotifyEnd(name: String) -> void | On Animation Notify End | keep | Engine event. Windowed notify closed. |

## Sequence

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| sequence.play | play(entity: P::Int) -> started: P::Bool, exec | Engine::Animation::Sequence::play | play(entity: Entity) -> bool | Play Sequence | keep | Starts or resumes; false without a Sequence Player or when disabled. End is reported by notify event "SequenceFinished" (Scripting::Events), not by return value. |
| sequence.pause | pause(entity: P::Int) -> void, exec | Engine::Animation::Sequence::pause | pause(entity: Entity) -> void | Pause Sequence | keep | Holds clock and sounds; actors, camera, input lock stay. |
| sequence.stop | stop(entity: P::Int) -> void, exec | Engine::Animation::Sequence::stop | stop(entity: Entity) -> void | Stop Sequence | keep | Rewinds to 0, stops sounds, camera back to gameplay, input lock lifts; sends "SequenceFinished" if it was running. |
| sequence.setTime | setTime(entity: P::Int, seconds: P::Float) -> void, exec | Engine::Animation::Sequence::setTime | setTime(entity: Entity, seconds: float) -> void | Set Sequence Time | keep | No events/sounds between old and new time; clamped (wrapped when looping). |
| sequence.getTime | getTime(entity: P::Int) -> seconds: P::Float, pure | Engine::Animation::Sequence::time | time(entity: Entity) -> float | Get Sequence Time | rename | Drops get prefix. Seconds; 0 without player. |
| sequence.duration | duration(entity: Int) -> seconds: Float (pure) | Engine::Animation::Sequence::duration | duration(entity: Entity) -> float | Get Sequence Duration | keep | Seconds; 0 while loading or without player. |
| sequence.isPlaying | isPlaying(entity: Int) -> playing: Bool (pure) | Engine::Animation::Sequence::isPlaying | isPlaying(entity: Entity) -> bool | Is Sequence Playing | keep | False when stopped, finished or paused. |
| sequence.bindSlot | bindSlot(entity: Int, binding: String, target: Int) -> void (exec) | Engine::Animation::Sequence::bindSlot | bindSlot(entity: Entity, binding: String, target: Entity) -> void | Bind Sequence Slot | keep | Binding is the actor slot NAME, not an index. target 0 restores the authored actor; invalid non-zero target logs a warning and leaves the binding unchanged. Works before load. |

## New enums

None. All strings (param, layer, state, slot, notify names) are authored per asset, not closed engine sets.

## Moved to other modules

None.

## Handles (member functions)

The free functions stay; the methods are the second door in. `Entity` is the only handle type these functions take as first parameter.

- `entity.animator()` returns an Animator view of the entity; every `Animator::fn(entity, ...)` is also a method:
  - `entity.animator().setParam(name, value)` ⇐ `Animator::setParam(entity, name, value)`
  - `entity.animator().param(name)` ⇐ `Animator::param(entity, name)`
  - `entity.animator().state()` ⇐ `Animator::state(entity)`
  - `entity.animator().setLayerWeight(layer, weight)` ⇐ `Animator::setLayerWeight(entity, layer, weight)`
  - `entity.animator().layerWeight(layer)` ⇐ `Animator::layerWeight(entity, layer)`
  - `entity.animator().playLayer(layer)` ⇐ `Animator::playLayer(entity, layer)`
  - `entity.animator().layerNames()` ⇐ `Animator::layerNames(entity)`
  - `Animator::notifiesOf(clip)` takes an asset, not an entity, so it has no method form.
- `entity.sequence()` returns a Sequence view of the entity:
  - `entity.sequence().play()` ⇐ `Sequence::play(entity)`
  - `entity.sequence().pause()` ⇐ `Sequence::pause(entity)`
  - `entity.sequence().stop()` ⇐ `Sequence::stop(entity)`
  - `entity.sequence().setTime(seconds)` ⇐ `Sequence::setTime(entity, seconds)`
  - `entity.sequence().time()` ⇐ `Sequence::time(entity)`
  - `entity.sequence().duration()` ⇐ `Sequence::duration(entity)`
  - `entity.sequence().isPlaying()` ⇐ `Sequence::isPlaying(entity)`
  - `entity.sequence().bindSlot(binding, target)` ⇐ `Sequence::bindSlot(entity, binding, target)`

## Open questions for the owner

1. The three `OnAnimationNotify*` hooks are engine events; they are listed here under `Animator` as the proposals placed them. Should they instead live in `Scripting::Events` (with a pointer here)? **Recommendation:** keep them under `Animator`, next to the functions that produce the notifies; `Scripting::Events` only gets a pointer.
2. Should a dedicated layer handle (`AnimatorLayer`) replace the repeated `layer: String` parameter? Not proposed; layers stay name-addressed. **Recommendation:** no, keep names (the index shifts on reorder), and add a layer handle only if layers gain more than three operations.
3. `Animator::notifiesOf` currently loads the clip as a side effect; with `Asset<AnimationClip>` keep or drop that behaviour? **Recommendation:** keep loading, so the call always returns the real list instead of an empty one for a non-resident clip.
4. Unverified: whether `Sequence::stop` is documented as rewinding (facts say it rewinds to 0 and sends "SequenceFinished"). **Recommendation:** document it as rewinding to 0 plus "SequenceFinished" if it was running, matching the current behaviour.
