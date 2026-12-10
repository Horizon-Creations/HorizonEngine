#include "HorizonScene/PlayerHost.h"
#include <cstdint>
#include <HorizonCode/HorizonCode.h>
#include <HorizonCode/HcCompiledLoader.h>   // HorizonCode::compiledClasses()
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <ContentManager/HAsset.h>
#include <HorizonCode/HcClassResolve.h>
#include <HorizonScene/EngineApi.h>         // HE::impl::player (the possession table)
#include <HorizonScene/EntityHost.h>        // the already-bound level characters
#include <HorizonScene/ScriptContext.h>     // the Lua/Python instances the events also reach
#include <Application/InputAssets.h>
#include <Diagnostics/Logger.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <type_traits>
#include <unordered_set>

namespace
{
// Every asset of `type` the manager can currently discover — moved into
// ContentManager::discoverAssets (the TypeRegistry refresh shares it); this
// thin wrapper keeps the call sites below unchanged.
std::vector<HE::UUID> discoverAssets(ContentManager& cm, HE::AssetType type)
{
	return cm.discoverAssets(type);
}
} // namespace

void PlayerHost::begin(HorizonCode::Runtime& runtime, ContentManager& cm,
                       const EntityHost* entities)
{
	end();
	m_runtime = &runtime;

	// Actions: logical name (asset stem — what mappings and events key on) + kind.
	for (const HE::UUID id : discoverAssets(cm, HE::AssetType::InputAction))
		if (const InputActionAsset* a = cm.getInputAction(id))
		{
			const ActionKind k = HE::inputActionIsAxis2D(a->json) ? ActionKind::Axis2D
			                   : HE::inputActionIsAxis(a->json)   ? ActionKind::Axis
			                                                      : ActionKind::Button;
			m_actions.push_back({ HE::inputActionNameFromPath(a->path), k,
			                      HE::inputActionRunsWhilePaused(a->json) });
		}

	// Bindings: the union of every mapping context in the project. An action
	// named in two contexts keeps the bindings of both (a duplicate counts once),
	// rather than whichever context happened to be applied last — and "last"
	// was never defined: discoverAssets hands back an unordered_map first and a
	// directory walk after it. The contexts are applied sorted by path, so the
	// order of the merged bindings (what a binding UI lists, and what a shape
	// conflict between two contexts falls back to) is the same on every machine.
	// Path and JSON are COPIED out before sorting: the getter's pointer is into
	// the asset pool, which the next load may move.
	std::vector<std::pair<std::string, std::string>> contexts;
	for (const HE::UUID id : discoverAssets(cm, HE::AssetType::InputMappingContext))
		if (const InputMappingContextAsset* m = cm.getInputMappingContext(id))
			contexts.emplace_back(m->path, m->json);
	std::sort(contexts.begin(), contexts.end(),
	          [](const auto& a, const auto& b) { return a.first < b.first; });
	size_t bound = 0;
	for (auto& [path, json] : contexts)
	{
		bound += HE::applyInputMappingContext(m_baseMapping, json);
		m_contextPaths.push_back(std::move(path));
	}

	// Player classes: one instance per Player asset. Characters are
	// only COUNTED — see the "What is NOT spawned here" note in the header.
	//
	// Sorted by path for the same reason as the contexts: the spawn order is
	// the local player order (controller i reads pad slot i), and discovery
	// order is an unordered_map followed by a directory walk. The paths are
	// copied out first, because the resolve below LOADS: every ancestor of a
	// class goes through the content manager, and its asset pool is a dense
	// vector that moves everything in it when it grows — a pointer taken
	// before the resolve, and the string it owns, is dead after it.
	std::vector<std::string> classPaths;
	for (const HE::UUID id : discoverAssets(cm, HE::AssetType::HorizonCodeClass))
		if (const HorizonCodeClassAsset* a = cm.getHorizonCodeClass(id))
			classPaths.push_back(a->path);
	std::sort(classPaths.begin(), classPaths.end());

	size_t characterClasses = 0;
	std::vector<std::string> playerClasses;
	for (const std::string& assetPath : classPaths)
	{
		// The RESOLVED engine base, not the raw string: a class deriving from
		// another class that is a Player is one too, and asking the
		// asset alone would miss every derived player in the project.
		const HorizonCode::ResolvedClass rc = HorizonCode::resolveClassAsset(cm, assetPath);
		if (HorizonCode::engineClassIsA(rc.engineBase, "PlayerCharacter"))
			++characterClasses;
		else if (HorizonCode::engineClassIsA(rc.engineBase, "Player"))
			playerClasses.push_back(assetPath);
	}

	// One Player per local player (Gameplay.md: couch co-op = several instances
	// of one class). The project says how many share the machine
	// (setLocalPlayerCount); every Player class is one at least, and the seats
	// past the classes are further instances of the LAST one, so a project with
	// one Player class and four local players gets four of it.
	const size_t seats = std::max(playerClasses.size(), m_localPlayerSetting);
	for (size_t i = 0; i < seats && !playerClasses.empty(); ++i)
	{
		const std::string& assetPath = playerClasses[std::min(i, playerClasses.size() - 1)];
		// Resolved per instance: the levels are moved into the runtime.
		HorizonCode::ResolvedClass rc = HorizonCode::resolveClassAsset(cm, assetPath);

		// A controller is not something you place in a level, so it stays a bare
		// instance with no entity of its own.
		//
		// Compiled class first (same per-asset hybrid as createObject), keyed by
		// the content-relative asset path; miss → the interpreted graph. Both
		// branches pass the identity from the ASSET rather than letting the
		// compiled one report its own: the asset is the authority on which base
		// class it derives from, and a generated library that predates a
		// baseClass edit would otherwise disagree with the editor.
		const HorizonCode::ClassIdentity cls{ assetPath, rc.engineBase, rc.chain };
		HorizonCode::InstanceId inst = 0;
		if (auto compiled = HorizonCode::compiledClasses().create(assetPath))
			inst = runtime.addCompiled(std::move(compiled), {}, cls);
		else
			inst = runtime.addLevels(std::move(rc.levels), {}, cls);
		if (!inst) continue;

		m_controllers.push_back(inst);
	}

	// No Player class in the project: the engine makes the players itself (owner
	// answer 32), bare instances of the engine base with no graph. Possession,
	// Player::localPlayer(0) and the events then work the same in every project.
	m_projectControllers = m_controllers.size();
	if (m_controllers.empty())
		for (size_t i = 0; i < m_localPlayerSetting; ++i)
			if (const HorizonCode::InstanceId inst = runtime.addLevels(
					{}, {}, HorizonCode::ClassIdentity{ "", "Player", {} }))
				m_controllers.push_back(inst);
	m_lastPossessed.assign(m_controllers.size(), 0u);

	// The local players (see the header): one per controller, at least one.
	// Their bindings are the shared base plus each player's own layer (see
	// "Rebinding" in the header); the base is kept apart so a rebind or a reset
	// can rebuild from it without going back to the content manager. All of it
	// is in place before any BeginPlay — a controller's BeginPlay may already
	// ask for a binding name.
	const size_t playerCount = std::max<size_t>(1, m_controllers.size());
	m_players.resize(playerCount);
	{
		HE::impl::Ctx ctx;
		for (size_t i = 0; i < playerCount; ++i)
		{
			LocalPlayer& p = m_players[i];
			if (m_controllers.size() >= 2)
				p.devices = InputDevices{ static_cast<int>(i), i == 0 };
			p.mapping = m_baseMapping;
			const std::string saved = HE::impl::prefs::getString(ctx, bindingsPrefsKey(i), "");
			if (!saved.empty() && p.overrides.fromJson(saved) && !p.overrides.empty())
			{
				p.overrides.applyTo(p.mapping);
				HE_LOG_INFO(Input, "%s", ("PlayerHost: player " + std::to_string(i + 1) + ": " +
				                          std::to_string(p.overrides.size()) +
				                          " action(s) with the player's own bindings").c_str());
			}
		}
	}
	if (m_controllers.size() >= 2)
		HE_LOG_INFO(Input, "%s", ("PlayerHost: " + std::to_string(m_controllers.size()) +
		                          " local players - controller N reads pad slot N, the first "
		                          "one also the keyboard and mouse").c_str());
	HE::impl::input::setBindingService({
		[this](const std::string& a, const std::string& d, size_t p) { return rebindBegin(a, d, p); },
		[this](size_t p)                                    { rebindCancel(p); },
		[this](size_t p)                                    { return isRebinding(p); },
		[this](size_t p)                                    { return rebindConflict(p); },
		[this](const std::string& a, const std::string& d, size_t p) { return bindingName(a, d, p); },
		[this](size_t p)                                    { resetBindings(p); },
		[this](size_t p)                                    { return saveBindings(p); } });
	m_bindingServiceInstalled = true;

	// Every controller is registered BEFORE any of them runs. A controller's
	// BeginPlay is now where the game spawns and possesses its character, so it
	// is graph code that asks player.controller() / player.possessed() — and it
	// must not get an answer that depends on which controller happens to start
	// first. That is why lifecycle firing is a second pass and not part of the
	// loop above.
	HE::impl::player::setControllers(m_controllers);

	// The characters that were already in the level, bound by EntityHost::begin
	// before this host started. They are picked up BEFORE any BeginPlay runs, so
	// a controller that possesses a placed character in its BeginPlay finds the
	// list already complete — and so does the no-controller fallback, which is
	// the only thing that reads it. Asking the runtime for the base class rather
	// than re-resolving the asset: the instance already carries the identity the
	// asset gave it, and that identity is what possession and Cast agree on.
	if (entities)
		for (const auto& [entityId, inst] : entities->instances())
			if (HorizonCode::engineClassIsA(runtime.baseClassOf(inst), "PlayerCharacter"))
				addCharacter(inst);

	for (const HorizonCode::InstanceId inst : m_controllers)
	{
		runtime.fireConstruct(inst);
		runtime.fireBeginPlay(inst);
	}

	if (m_projectControllers > 0 || characterClasses > 0)
		HE_LOG_INFO(Input, "%s",
			("PlayerHost: spawned " + std::to_string(m_projectControllers) + " controller(s), " +
			 std::to_string(m_actions.size()) + " action(s), " +
			 std::to_string(bound) + " binding entrie(s)").c_str());
	// The one line that saves the half hour of "why is my character not there":
	// nothing is missing, nobody asked for it.
	if (characterClasses > 0)
		HE_LOG_INFO(Input, "%s",
			(std::to_string(characterClasses) + " PlayerCharacter classes found, none spawned "
			 "automatically - spawn one from your Player with Create Object").c_str());
	// Neither a controller nor a character class anywhere: the session starts
	// with no player in it and, until this line existed, said nothing at all.
	// Everything a beginner does next depends on there being one, so the silence
	// was the single most expensive one in the engine — you press Play, nothing
	// moves, and the log is empty.
	//
	// A menu or cutscene scene legitimately has no player, which is why this
	// says what is missing rather than claiming something is broken. It fires
	// once per play session.
	// A Lua or Python project has neither and is not broken: its entity
	// scripts receive the same actions through onInputPressed and friends. So
	// this says what is missing for a HorizonCode player, and what the other
	// languages have instead, rather than declaring the session deaf.
	if (m_projectControllers == 0 && characterClasses == 0)
		HE_LOG_WARN(Input, "%s",
			"PlayerHost: no Player and no PlayerCharacter class in this project - "
			"no HorizonCode player will respond to input (Lua/Python entity scripts still "
			"receive onInputPressed/onInputReleased/onInputAxis). For a HorizonCode player "
			"create them in the Content Browser under Gameplay, then spawn the character "
			"from the controller's Begin Play with Create Object and take it over with Possess");
}

void PlayerHost::setTextScripts(ScriptContext* scripts, const TextScriptInstances* instances)
{
	// The alias in the header has to BE ScriptContext::InstanceMap, or the
	// pointer the apps hand over would point at a map of some other shape.
	static_assert(std::is_same_v<TextScriptInstances, ScriptContext::InstanceMap>,
	              "PlayerHost::TextScriptInstances must match ScriptContext::InstanceMap");
	m_scripts         = scripts;
	m_scriptInstances = instances;
}

// Nothing else ever removes from m_characters, and characters are spawned and
// destroyed all game long: without this the list would grow for every character
// the level ever spawned and fire at dead instances. addCharacter() reaps too,
// because a project WITH controllers never reaches the fallback in
// fireInputEvent. The runtime may not be up yet: an entity class's BeginPlay can
// Create Object before begin() ever runs.
void PlayerHost::pruneDeadCharacters()
{
	if (m_runtime)
		std::erase_if(m_characters,
		              [this](HorizonCode::InstanceId i){ return !m_runtime->alive(i); });
}

void PlayerHost::addCharacter(HorizonCode::InstanceId instance)
{
	if (instance == 0) return;
	pruneDeadCharacters();
	// A class spawned twice is two characters, but the SAME instance registered
	// twice would be fired at twice per event.
	if (std::find(m_characters.begin(), m_characters.end(), instance) != m_characters.end()) return;
	m_characters.push_back(instance);
}

uint32_t PlayerHost::playerRef(size_t player) const
{
	// Player i is controller i; without a Player class the engine's bare one.
	if (player < m_controllers.size()) return m_controllers[player];
	return m_projectControllers == 0 && !m_controllers.empty() ? m_controllers.front() : 0u;
}

void PlayerHost::fireInputEvent(size_t player, const std::string& event,
                                const HorizonCode::Value& arg)
{
	// The event's elem is the Player it came from: what a native class's
	// onInputPressed(player, action) answers (Engine/Class.h). A graph's input
	// nodes have no elem filter, so they hear it as before.
	const int who = static_cast<int>(playerRef(player));
	// No Player class in the project, so the engine's own player has no graph to
	// hear it: the pre-possession behaviour, so a project whose characters
	// handle their own input keeps working unchanged — unless something did
	// possess a character for that player, which then hears it as usual.
	if (m_projectControllers == 0)
	{
		const HorizonCode::InstanceId pawn =
			m_controllers.empty() ? 0u : HE::impl::player::possessed(m_controllers.front());
		if (pawn != 0 && m_runtime->alive(pawn))
		{
			m_runtime->fireEvent(pawn, event, who, arg);
			return;
		}
		pruneDeadCharacters();
		for (const HorizonCode::InstanceId inst : m_characters)
			m_runtime->fireEvent(inst, event, who, arg);
		return;
	}
	// Player i is controller i (there is one player per controller whenever
	// there is a controller at all).
	if (player >= m_controllers.size()) return;
	const HorizonCode::InstanceId ctrl = m_controllers[player];
	// The controller ALWAYS gets it — possessing a character makes the
	// controller forward input, it does not make the controller passive.
	m_runtime->fireEvent(ctrl, event, who, arg);
	const HorizonCode::InstanceId pawn = HE::impl::player::possessed(ctrl);
	if (pawn != 0 && m_runtime->alive(pawn))
		m_runtime->fireEvent(pawn, event, who, arg);
}

void PlayerHost::tick(const Input& input, float dt, const MouseFrame& mouse, bool locked)
{
	if (!m_runtime) return;

	// Which device each player's hands are on, before anything is silenced: a
	// prompt is mostly read in a menu. Something HELD decides it, never an axis
	// at rest or the mouse moving, so a drifting stick does not flip every
	// prompt on screen; with both in use at once it stays where it was.
	for (LocalPlayer& p : m_players)
	{
		bool keys = false, pad = false;
		if (p.devices.keyboardMouse)
		{
			keys = mouse.buttons != 0;
			for (int sc = 1; sc < SDL_SCANCODE_COUNT && !keys; ++sc)
				keys = input.IsKeyDown(static_cast<SDL_Scancode>(sc));
		}
		// Slot -1 is every pad merged, which is what a lone player holds.
		for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT && !pad; ++b)
			pad = input.isGamepadButtonDown(static_cast<SDL_GamepadButton>(b), p.devices.gamepadSlot);
		for (int a = 0; a < SDL_GAMEPAD_AXIS_COUNT && !pad; ++a)
			pad = std::abs(input.gamepadAxisFiltered(static_cast<SDL_GamepadAxis>(a),
			                                         p.devices.gamepadSlot)) > 0.5f;
		if (!p.devices.keyboardMouse)  p.lastDevice = HE::BindingDevice::Gamepad;
		else if (pad != keys)          p.lastDevice = pad ? HE::BindingDevice::Gamepad
		                                                  : HE::BindingDevice::KeyboardMouse;
	}

	// The captures first, on the raw device state: the mapping below is exactly
	// what a menu has silenced. A capture that finishes this frame keeps the
	// frame silent too (wasRebinding) — its release is not a gameplay event.
	// One player's rebind silences every player: it runs in a menu, and a menu
	// holds the whole session.
	const bool wasRebinding = isRebinding();
	for (size_t i = 0; i < m_players.size(); ++i)
	{
		LocalPlayer& p = m_players[i];
		const std::string who = m_players.size() > 1 ? "Player " + std::to_string(i + 1) + ": " : "";
		switch (p.capture.update(input, mouse, p.devices))
		{
		case HE::BindingCapture::Result::Captured:
		{
			const ActionBinding b = p.capture.captured();
			const std::vector<std::string> others = HE::bindingConflicts(p.mapping, p.rebindAction, b);
			p.rebindConflict.clear();
			for (const std::string& o : others)
				p.rebindConflict += (p.rebindConflict.empty() ? "" : ", ") + o;
			p.overrides.set(p.rebindAction, p.capture.device(), { b });
			p.mappingDirty = true;
			HE_LOG_INFO(Input, "%s", (who + "Rebound " + p.rebindAction + " to " +
			                          HE::bindingDisplayName(b)).c_str());
			if (!others.empty())
				HE_LOG_WARN(Input, "%s", (who + HE::bindingDisplayName(b) + " is now bound to " +
				                          p.rebindAction + " and also to " + p.rebindConflict).c_str());
			break;
		}
		case HE::BindingCapture::Result::Cancelled:
			HE_LOG_INFO(Input, "%s", (who + "Rebinding " + p.rebindAction + " cancelled").c_str());
			break;
		case HE::BindingCapture::Result::None:
			break;
		}
		if (p.mappingDirty) rebuildMapping(p, input, mouse);
	}
	const bool rebinding = wasRebinding || isRebinding();

	for (LocalPlayer& p : m_players) p.mapping.tick(input, mouse, p.devices);

	// Tick still fires while paused — with dt 0, so anything integrating against
	// it stands still. That is what lets a controller keep driving a pause menu
	// without a second, pause-only tick channel.
	for (const HorizonCode::InstanceId inst : m_controllers)
		m_runtime->fireTick(inst, dt);

	// Gameplay.Player's events, from the table as it stands now: possession
	// happens anywhere (any graph, any script) and the table has no runtime to
	// fire from, so the host compares each player's character with last frame's.
	// A character whose object is gone was destroyed: the player hears it once
	// and no longer possesses it.
	for (size_t i = 0; i < m_controllers.size() && i < m_lastPossessed.size(); ++i)
	{
		const HorizonCode::InstanceId ctrl = m_controllers[i];
		HorizonCode::InstanceId now = HE::impl::player::possessed(ctrl);
		const HorizonCode::InstanceId last = m_lastPossessed[i];
		if (last != 0 && !m_runtime->alive(last))
		{
			if (now == last) { HE::impl::player::unpossess(ctrl); now = 0; }
			m_runtime->fireOnCharacterDestroyed(ctrl, last);
		}
		if (now != 0 && now != last && m_runtime->alive(now))
			m_runtime->fireOnPossessed(ctrl, now);
		m_lastPossessed[i] = HE::impl::player::possessed(ctrl);
	}

	// A pause silences input by DEFAULT: without that the player keeps shooting
	// through the pause menu, because the mapping below never stopped reading
	// the keyboard. The mapping is still ticked (above) either way — dropping
	// its tick would make a key held across the pause look like a fresh press on
	// resume. Events that fall in a pause are dropped, never queued.
	//
	// This is the reason isPaused() asks about PAUSE REASONS rather than about
	// the clock standing still: a hit-stop also holds the clock at zero, and a
	// 100 ms freeze that swallows the player's button press is a bug. A freeze
	// stops the world; it does not stop the player being heard.
	const bool paused = HE::impl::time::isPaused();

	// UI-only routing silences gameplay input for the same reason a pause does,
	// and lets the same actions through: the one the author marked "run while
	// paused". Without that exception the key that opened a menu could not close
	// it, because in UI-only mode nothing else reaches the controller. Both
	// conditions ask "is the game being played right now", so they share the
	// author's answer rather than growing a second flag that can contradict it.
	const bool uiOnly = HE::impl::input::mode() == HE::impl::input::Mode::UIOnly;
	// A cutscene's lock is the third such reason, with the same exception: the
	// key that skips the cutscene is an action the author marked the same way.
	const bool silenced = paused || uiOnly || locked;

	// The text-script side of every event below: the same event, to every
	// Lua/Python instance of the session (see the header). Written once as a
	// lambda so the three shapes cannot drift apart in who they reach.
	const bool textScripts = m_scripts && m_scriptInstances && !m_scriptInstances->empty();
	auto eachScript = [&](auto&& fn)
	{
		if (!textScripts) return;
		for (const auto& [entityId, inst] : *m_scriptInstances) fn(inst);
	};
	// Every input event carries the Player whose slot it came from (Input.md):
	// Lua and Python get it first, as an Engine.Player (onInputPressed(self,
	// player, action)), native classes through the event's elem.
	auto toScripts = [&](const char* fn, std::vector<HorizonCode::Value> args)
	{
		eachScript([&](uint64_t inst){ m_scripts->callRpc(inst, fn, args); });
	};

	// The frame's action states per player, published for the polling rows
	// (HE::impl::input::actionDown/…) once the loop has decided what fired.
	// A silenced action is published as released with a zero axis — the same
	// answer the events give, so a poll and a handler never disagree.
	for (size_t i = 0; i < m_players.size(); ++i)
	{
		const InputMapping& m = m_players[i].mapping;
		// Typed, so Lua and Python get it as their Engine.Player object.
		HorizonCode::Value player = HorizonCode::Value::ofRef(playerRef(i));
		player.typeName = "handle:Player";
		std::vector<HE::impl::input::ActionState> states;
		states.reserve(m_actions.size());
		for (const ActionInfo& a : m_actions)
		{
			HE::impl::input::ActionState st;
			st.name = a.name;
			// A rebind in progress silences EVERYTHING, the run-while-paused actions
			// included: the press being captured, or the Start that cancels it, must
			// not also fire the pause menu's own action.
			if ((silenced && !a.runWhilePaused) || rebinding) { states.push_back(std::move(st)); continue; }
			const HorizonCode::Value action = HorizonCode::Value::ofString(a.name);
			switch (a.kind)
			{
			case ActionKind::Axis:
			{
				// Per-frame, like the Tick event — graphs use it as their movement
				// pump. The value is NOT scaled by dt here: a key axis is a held
				// state the graph integrates itself, and a mouse-sourced one is
				// already a displacement. Doing it here would be wrong for both.
				const float v = m.axisValue(a.name);
				fireInputEvent(i, HE::inputEventAxis(a.name), HorizonCode::Value::ofFloat(v));
				toScripts("onInputAxis", { player, action, HorizonCode::Value::ofFloat(v) });
				st.x = v;
				break;
			}
			case ActionKind::Axis2D:
			{
				float x = 0.0f, y = 0.0f;
				m.axis2DValue(a.name, x, y);
				fireInputEvent(i, HE::inputEventAxis2D(a.name),
				               HorizonCode::Value::ofVec2(glm::vec2(x, y)));
				toScripts("onInputAxis2D", { player, action, HorizonCode::Value::ofFloat(x),
				                             HorizonCode::Value::ofFloat(y) });
				st.x = x; st.y = y;
				break;
			}
			case ActionKind::Button:
			{
				const bool pressed  = m.justPressed(a.name);
				const bool released = m.justReleased(a.name);
				if (pressed)  fireInputEvent(i, HE::inputEventPressed(a.name), {});
				if (released) fireInputEvent(i, HE::inputEventReleased(a.name), {});
				st.down     = m.isPressed(a.name);
				st.pressed  = pressed;
				st.released = released;
				if (pressed)  toScripts("onInputPressed", { player, action });
				if (released) toScripts("onInputReleased", { player, action });
				break;
			}
			}
			states.push_back(std::move(st));
		}
		HE::impl::input::setActions(std::move(states), i);
	}
}

void PlayerHost::end()
{
	HE::impl::player::clear();
	if (m_runtime)
		for (const HorizonCode::InstanceId inst : m_controllers)
			m_runtime->destroy(inst); // fires "Destruct"
	m_controllers.clear();
	m_projectControllers = 0;
	m_lastPossessed.clear();
	m_characters.clear();
	m_actions.clear();
	m_baseMapping.clear();
	m_contextPaths.clear();
	m_players.clear();
	if (m_bindingServiceInstalled)
	{
		HE::impl::input::setBindingService({});
		m_bindingServiceInstalled = false;
	}
	m_runtime = nullptr;
	m_scripts         = nullptr;
	m_scriptInstances = nullptr;
	// The polling rows answer "nothing" outside a session, not "whatever the
	// last frame of the previous one held".
	HE::impl::input::clearActions();
}

PlayerHost::~PlayerHost()
{
	// The service's functions capture `this`; a host that dies mid-session
	// (a test without end(), an app torn down early) must not leave the rows
	// calling into freed memory.
	if (m_bindingServiceInstalled) HE::impl::input::setBindingService({});
}

// ── Rebinding ────────────────────────────────────────────────────────────────

std::string PlayerHost::bindingsPrefsKey(size_t player)
{
	return "input.overrides." + std::to_string(player);
}

const InputMapping& PlayerHost::mapping(size_t player) const
{
	static const InputMapping kEmpty;
	return player < m_players.size() ? m_players[player].mapping : kEmpty;
}

const HE::BindingOverrides& PlayerHost::bindingOverrides(size_t player) const
{
	static const HE::BindingOverrides kEmpty;
	return player < m_players.size() ? m_players[player].overrides : kEmpty;
}

const std::string& PlayerHost::rebindConflict(size_t player) const
{
	static const std::string kNone;
	return player < m_players.size() ? m_players[player].rebindConflict : kNone;
}

bool PlayerHost::isRebinding(size_t player) const
{
	if (player != kAllPlayers) return player < m_players.size() && m_players[player].capture.busy();
	return std::any_of(m_players.begin(), m_players.end(),
	                   [](const LocalPlayer& p) { return p.capture.busy(); });
}

bool PlayerHost::rebindBegin(const std::string& action, const std::string& device, size_t player)
{
	if (!m_runtime || player >= m_players.size()) return false;
	HE::BindingDevice dev;
	if (!HE::bindingDeviceFromName(device, dev))
	{
		HE_LOG_WARN(Input, "%s", ("Rebind: unknown device \"" + device +
		                          "\" - use \"keyboard\" or \"gamepad\"").c_str());
		return false;
	}
	LocalPlayer& p = m_players[player];
	// The desk is player 1's (see "Local players" in the header): a capture
	// for anyone else would listen to keys that never reach their mapping.
	if (dev == HE::BindingDevice::KeyboardMouse && !p.devices.keyboardMouse)
	{
		HE_LOG_WARN(Input, "%s", ("Rebind: player " + std::to_string(player + 1) +
		                          " has no keyboard - only player 1 does").c_str());
		return false;
	}
	const auto it = std::find_if(m_actions.begin(), m_actions.end(),
	                             [&](const ActionInfo& a) { return a.name == action; });
	if (it == m_actions.end())
	{
		HE_LOG_WARN(Input, "%s", ("Rebind: no input action named \"" + action + "\"").c_str());
		return false;
	}
	// An axis needs a direction per key (which of W/S is "up"?) — a question
	// this row has no parameter for yet, so it says no rather than guess.
	if (it->kind != ActionKind::Button)
	{
		HE_LOG_WARN(Input, "%s", ("Rebind: \"" + action + "\" is an axis - only button "
		                          "actions can be rebound so far").c_str());
		return false;
	}
	p.rebindAction = action;
	p.rebindConflict.clear();
	p.capture.arm(dev);
	return true;
}

void PlayerHost::rebindCancel(size_t player)
{
	for (size_t i = 0; i < m_players.size(); ++i)
	{
		if (player != kAllPlayers && i != player) continue;
		LocalPlayer& p = m_players[i];
		if (p.capture.busy())
			HE_LOG_INFO(Input, "%s", ("Rebinding " + p.rebindAction + " cancelled").c_str());
		p.capture.cancel();
	}
}

std::string PlayerHost::bindingName(const std::string& action, const std::string& device,
                                    size_t player) const
{
	HE::BindingDevice dev;
	if (player >= m_players.size() || !HE::bindingDeviceFromName(device, dev)) return {};
	const auto* rows = m_players[player].mapping.actionBindings(action);
	if (!rows) return {};
	std::string out;
	for (const ActionBinding& b : *rows)
		if (HE::bindingBelongsTo(b, dev))
			out += (out.empty() ? "" : " / ") + HE::bindingDisplayName(b);
	return out;
}

std::string PlayerHost::glyphName(const std::string& action, size_t player) const
{
	if (player >= m_players.size()) return {};
	const LocalPlayer& p = m_players[player];
	const auto* rows = p.mapping.actionBindings(action);
	if (!rows) return {};
	const HE::BindingDevice other = p.lastDevice == HE::BindingDevice::Gamepad
		? HE::BindingDevice::KeyboardMouse : HE::BindingDevice::Gamepad;
	for (const HE::BindingDevice dev : { p.lastDevice, other })
		for (const ActionBinding& b : *rows)
			if (HE::bindingBelongsTo(b, dev)) return HE::bindingDisplayName(b);
	return {};
}

void PlayerHost::resetBindings(size_t player)
{
	if (player >= m_players.size()) return;
	LocalPlayer& p = m_players[player];
	p.capture.cancel();
	p.overrides.clear();
	p.rebindConflict.clear();
	// Not rebuilt here: this is called from a script, mid-frame, with no input
	// in hand. The next tick rebuilds against that frame's.
	p.mappingDirty = true;
}

bool PlayerHost::saveBindings(size_t player)
{
	if (player != kAllPlayers && player >= m_players.size()) return false;
	HE::impl::Ctx ctx;
	for (size_t i = 0; i < m_players.size(); ++i)
	{
		if (player != kAllPlayers && i != player) continue;
		const HE::BindingOverrides& o = m_players[i].overrides;
		if (o.empty())
			HE::impl::prefs::remove(ctx, bindingsPrefsKey(i));
		else
			HE::impl::prefs::setString(ctx, bindingsPrefsKey(i), o.toJson());
	}
	return true;
}

void PlayerHost::rebuildMapping(LocalPlayer& p, const Input& input, const MouseFrame& mouse)
{
	p.mapping = m_baseMapping;
	p.overrides.applyTo(p.mapping);
	// A fresh mapping has never seen a key: without this tick, whatever the
	// player is holding would read as pressed THIS frame and fire again.
	p.mapping.tick(input, mouse, p.devices);
	p.mappingDirty = false;
}
