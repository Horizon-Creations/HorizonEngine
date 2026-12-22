#include "AnimatorStateMachineEditorPanel.h"
#include "EditorToolbar.h"   // shared toolbar strip
#include <cstdint>
#include "EditorApplication.h"      // AppContext
#include "EditorAssetTypeCache.h"   // shared, invalidatable path → AssetType sniff
#include "EditorPanelState.h"       // shared per-tab state map + lazy asset open
#include "EditorHelp.h"             // "State Machine/<label>" scopes for the tooltips
#include "EditorWidgets.h"          // shared Content-Browser asset drop target
#include "GraphEditor.h"            // shared node-graph canvas frontend
#include "HcGraphHost.h"            // the HorizonCode half of that canvas (sync graph)
#include "HcEditorUtil.h"
#include <HorizonCode/HorizonCode.h>
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <AnimatorStateMachine/AnimatorStateMachineGraph.h>
#include <HorizonScene/AnimationStateMachineSystem.h>
#include <HorizonScene/HcCodegen.h>   // in-editor compile check (Compile button)
#include <HorizonScene/Components/AnimatorStateMachineComponent.h>
#include <HorizonScene/HorizonWorld.h>
#include <Types/Enums.h>
#include <Diagnostics/Logger.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace AnimatorStateMachineEditorPanel
{

struct State
{
	bool        loaded = false;
	std::string relPath, name;
	HE::UUID    assetId;
	HE::AnimatorStateMachineGraph graph;
	bool        dirty = false;
	// Last state the peers have seen — see CollabDocSync. One per document: the
	// sync graph below is the asset's second one (Scope::LogicGraph).
	CollabDocSync::DocMirror collabMirror;
	CollabDocSync::DocMirror collabSyncMirror;

	GraphEditor::State geState;
	// shortcut: the Any State node's place is not saved, it is put above the
	// states on every load. Give it a key in the asset when somebody misses it.
	ImVec2 anyStatePos = ImVec2(60.0f, 60.0f);
	// The transition whose "+ Condition" was pressed and that has nothing typed
	// into its new row yet (-1 = none). See the blank row in render().
	int    blankConditionOn = -1;

	// ── The sync graph ───────────────────────────────────────────────────────
	// The second half of the asset: a HorizonCode graph fired once per frame per
	// animated entity, whose one job is to read that character and write this
	// machine's parameters. Unreal keeps the same two things in one Animation
	// Blueprint — EventGraph next to AnimGraph — and for the same reason: the
	// parameters are the seam between them, so authoring them apart would mean
	// keeping two files in step by hand.
	bool               showSync = false;   // which of the two the canvas shows
	HorizonCode::Graph syncGraph;
	GraphEditor::State syncGe;
	int                syncSelected = 0;

	// The sync graph's in-editor compile check (the Compile button) — the same
	// hccg::generate an export runs, remembered for the toolbar readout. An
	// error anchors to a node so "Show node" can jump to it.
	bool        syncCompileHas  = false;
	bool        syncCompileOk   = false;
	std::string syncCompileMsg;
	int         syncCompileNode = 0;
};

static AssetPanelState<State> s_states;

// The canvas node that stands for "every state": the source of the transitions
// with fromAnyState. Not a state, so it has an id none can have (they start at 1).
constexpr int kAnyStateNode = -1;

// The reset a reload needs: drop `loaded` so the next frame re-reads the file,
// clear `dirty` (anything "unsaved" is stale once a peer's change has landed),
// and clear both collab mirrors so the first diff after the reload compares
// against the document that is about to replace them, not the old one.
static void resetStateForReload(State& st)
{
	st.loaded = false;
	st.dirty = false;
	st.collabMirror = {};
	st.collabSyncMirror = {};
}

static State& stateFor(const std::string& path, AppContext& ctx)
{
	State& st = s_states[path];
	if (st.loaded || !ctx.contentManager) return st;

	st.assetId = openPanelAsset(ctx, path, st.name, st.relPath);

	if (const AnimatorStateMachineAsset* asset = ctx.contentManager->getAnimatorStateMachine(st.assetId))
	{
		if (!asset->graphJson.empty())
		{
			HE::AnimatorStateMachineGraph parsed;
			if (HE::animatorStateMachineFromJson(asset->graphJson, parsed)) st.graph = std::move(parsed);
		}
		if (!st.graph.states.empty())
		{
			// Above the topmost state, over the leftmost: in view, and on nobody.
			st.anyStatePos = ImVec2(st.graph.states[0].x, st.graph.states[0].y);
			for (const auto& s : st.graph.states)
				st.anyStatePos = ImVec2(std::min(st.anyStatePos.x, s.x), std::min(st.anyStatePos.y, s.y));
			st.anyStatePos.y -= 80.0f;
		}
		if (!asset->syncGraphJson.empty())
		{
			HorizonCode::Graph parsed;
			if (HorizonCode::fromJson(asset->syncGraphJson, parsed)) st.syncGraph = std::move(parsed);
		}
	}

	// A sync graph has exactly one entry point and it is not optional, so it is
	// there from the start rather than something to remember. Seeded WITHOUT
	// marking dirty: merely opening the view must not decide to write a chunk
	// into an asset that never had one.
	if (st.syncGraph.nodes.empty())
	{
		HorizonCode::Node ev;
		ev.type = HorizonCode::NodeType::Event;
		ev.s = "Update";
		ev.hasArg = true; ev.propType = HorizonCode::PinType::Float;   // dt
		ev.x = 60.0f; ev.y = 60.0f;
		st.syncGraph.addNode(std::move(ev));
	}

	st.loaded = true;
	return st;
}

bool isAnimatorStateMachineAsset(const std::string& path)
{
	return EditorAssetTypeCache::is(path, HE::AssetType::AnimatorStateMachine);
}

bool isDirty(const std::string& assetPath) { return s_states.dirty(assetPath); }

void appendDirtyPaths(std::vector<std::string>& out) { s_states.appendDirtyPaths(out); }
CollabDocSync::DocBindings collabDocs(const std::string& assetPath)
{
	State* st = s_states.find(assetPath);
	if (!st || !st->loaded) return {};
	CollabDocSync::DocBindings out;
	out.push_back({ CollabDocSync::Scope::Primary,
	                CollabDocSync::forAnimatorGraph(st->graph), &st->collabMirror });
	// The sync graph rode only on the whole-file autosave before, which re-reads
	// the peer's tab (canvas state gone) a second after every edit.
	out.push_back({ CollabDocSync::Scope::LogicGraph,
	                CollabDocSync::forHorizonCodeGraph(st->syncGraph), &st->collabSyncMirror });
	return out;
}

void forget(const std::string& assetPath) { s_states.forget(assetPath); }

// The tab's two graphs into `asset` — what a save writes, and what the
// recovery copy (appendSnapshots) writes into a copy of the asset.
static void encodeInto(const State& st, AnimatorStateMachineAsset& asset)
{
	asset.graphJson = HE::animatorStateMachineToJson(st.graph);
	// An UNTOUCHED sync graph is written as no chunk at all, so an asset that
	// never got one stays byte-identical to what it was before sync graphs
	// existed. "Untouched" is not "empty": the view seeds the Update event on
	// open, so the bare seed — one event, nothing wired, nothing declared — has
	// to count as nothing too.
	const bool syncUntouched =
		st.syncGraph.links.empty() && st.syncGraph.variables.empty() &&
		(st.syncGraph.nodes.empty() ||
		 (st.syncGraph.nodes.size() == 1 &&
		  st.syncGraph.nodes[0].type == HorizonCode::NodeType::Event &&
		  st.syncGraph.nodes[0].s == "Update"));
	asset.syncGraphJson = syncUntouched ? std::string() : HorizonCode::toJson(st.syncGraph);
}

void appendSnapshots(AppContext& ctx, std::vector<HE::Ed::AssetSnapshotSource>& out)
{
	ContentManager* cm = ctx.contentManager;
	if (!cm) return;
	s_states.forEach([&](const std::string&, State& st) {
		if (!st.dirty || st.relPath.empty()) return;
		out.push_back({ cm->resolveSavePath(st.relPath), [cm, &st](const std::string& dest) {
			const AnimatorStateMachineAsset* a = cm->getAnimatorStateMachine(st.assetId);
			if (!a) return false;
			AnimatorStateMachineAsset copy = *a;
			encodeInto(st, copy);
			return cm->writeAssetTo(copy, dest);
		} });
	});
}

// Persist a tab's graph. The header's Save button AND the close/quit prompt's
// "Save All" both come through here, so the two can never drift apart.
static bool saveToDisk(State& st, AppContext& ctx)
{
	if (!ctx.contentManager) return false;
	AnimatorStateMachineAsset* asset = ctx.contentManager->getAnimatorStateMachineMutable(st.assetId);
	if (!asset) return false;
	encodeInto(st, *asset);
	if (!ctx.contentManager->saveAsset(*asset)) return false;
	st.dirty = false;
	// Live entities already using this asset should reflect the edit now, not only
	// the next time their own stateMachineAssetId changes — same idea as
	// InvalidateMaterial after a Material save.
	if (ctx.world)
		for (auto [e, sm] : ctx.world->registry().view<AnimatorStateMachineComponent>().each())
			if (sm.stateMachineAssetId == st.assetId) AnimationStateMachineSystem::markConfigDirty(sm);
	HE_LOG_INFO(Editor, "%s",
		("AnimatorStateMachineEditor: saved '" + st.name + "'").c_str());
	return true;
}

bool reloadFromDisk(const std::string& assetPath)
{
	// A collaboration peer's change just landed in the file. Dropping `loaded`
	// makes the next frame re-read it while the rest of the State survives.
	// Dirty is cleared deliberately: while a peer holds the asset's lock this
	// panel is read-only anyway, so anything "unsaved" here is stale.
	auto* st = s_states.find(assetPath);
	if (!st) return false;
	resetStateForReload(*st);
	return true;
}

// ── Addressed content-relatively (the MCP animator tools) ───────────────────
// This panel's states are keyed by the tab bar's ABSOLUTE path; MCP addresses
// assets content-relatively. So the lookup is a walk on State::relPath, the same
// shape InputAssetPanel's and TypeAssetPanel's have and for the same reason: two
// conventions, one of which is the tab bar's and not ours to change. Deliberately
// NOT keyed on `loaded` — after a reload that flag is false while the tab still
// holds the asset.
namespace
{
State* stateByContentPath(const std::string& contentPath)
{
	if (contentPath.empty()) return nullptr;
	State* found = nullptr;
	s_states.forEach([&](const std::string&, State& st) {
		if (!found && st.relPath == contentPath) found = &st;
	});
	return found;
}
} // namespace

bool isDirtyByContentPath(const std::string& contentPath)
{
	const State* st = stateByContentPath(contentPath);
	return st && st->dirty;
}

bool reloadByContentPath(const std::string& contentPath)
{
	State* st = stateByContentPath(contentPath);
	if (!st) return false;
	// The same reset reloadFromDisk does, and safe for the same reason: the
	// MCP tools refuse outright when this tab has unsaved edits
	// (McpAnimatorHooks), so there is never anything precious to clear here.
	resetStateForReload(*st);
	return true;
}


// The sync graph's Compile button: run the exact translation an export would —
// one self-contained ClassSource, keyed by the asset path the way both the
// export loop and AnimatorHost::bind key it — and remember the verdict for the
// toolbar readout. Same round-trip through JSON the class tabs' check does, so
// the check sees what a SHIPPED asset would contain, unsaved edits included.
static void runSyncCompileCheck(State& st)
{
	std::vector<HE::hccg::ClassSource> sources;
	HE::hccg::ClassSource src;
	src.key = src.label = st.relPath.empty() ? st.name : st.relPath;
	HorizonCode::fromJson(HorizonCode::toJson(st.syncGraph), src.graph);
	sources.push_back(std::move(src));
	const HE::hccg::Result res = HE::hccg::generate(sources, {});

	st.syncCompileHas  = true;
	st.syncCompileNode = 0;
	if (!res.fallbacks.empty())
	{
		const HE::hccg::Result::Fallback& mine = res.fallbacks.front();
		st.syncCompileOk   = false;
		st.syncCompileMsg  = mine.reason;
		st.syncCompileNode = mine.node;
		// Jump to the offending node right away, like the class tabs do.
		if (const HorizonCode::Node* n = st.syncGraph.findNode(mine.node))
		{
			st.syncSelected     = n->id;
			st.syncGe.focusNode = n->id;
			st.syncGe.selected  = n->id;
		}
	}
	else
	{
		size_t lines = 0;
		for (const auto& f : res.files)
			lines += (size_t)std::count(f.contents.begin(), f.contents.end(), '\n');
		st.syncCompileOk  = true;
		st.syncCompileMsg = "Compiles clean — " + std::to_string(lines) + " lines of C++";
		if (!res.warnings.empty())
			st.syncCompileMsg += " (" + std::to_string(res.warnings.size()) + " warning(s), see log)";
		for (const auto& w : res.warnings)
			HE_LOG_WARN(Editor, "%s", ("Sync graph compile check: " + w).c_str());
	}
}

bool save(AppContext& ctx, const std::string& assetPath)
{
	State* st = s_states.find(assetPath);
	// A tab this panel never opened has nothing to write — the caller asks every
	// panel about every path, so "not mine" must read as success.
	if (!st || !st->dirty) return true;
	return saveToDisk(*st, ctx);
}

namespace
{
// Scale embedded ImGui widgets to the canvas zoom (same technique Material/
// HorizonCode/ParticleGraph node bodies use) — the one copy lives with the canvas.
using GraphEditor::pushWidgetScale;
using GraphEditor::popWidgetScale;

// ── What a sync graph is allowed to do ───────────────────────────────────────
// Deliberately narrow. This graph runs inside the animation phase, once per
// frame for every character the machine animates, and its job is one sentence:
// read the character, write the parameters. A graph that can also switch scenes
// or spawn objects is a graph someone will eventually use to do that, from a
// place in the frame where it is the wrong thing to do.
//
// The restriction is data, honoured by both the add menu and the drag-off menu
// (see HcGraphHost::MenuOpts::apiGroups) — filtering one and not the other
// leaves the palette looking restricted while a pin drag hands over everything.
const HcGraphHost::MenuOpts& syncMenus()
{
	static const HcGraphHost::MenuOpts m = []{
		HcGraphHost::MenuOpts o;
		// "Flow" is in, but pared down. Not because control flow is wanted here
		// — the graph only pulls values off its owner — but because Cast is an
		// EXEC node, so a graph with no exec flow at all could not cast. What
		// goes is everything that makes a graph remember something across
		// frames or split into branches of work: this thing runs once a frame
		// and computes numbers.
		o.addCategories = { "Flow", "Reference", "Literals", "Math", "Logic",
		                    "Variables", "Debug" };
		o.addExcluded = { HorizonCode::NodeType::Sequence, HorizonCode::NodeType::Delay,
		                  HorizonCode::NodeType::DoOnce,   HorizonCode::NodeType::FlipFlop,
		                  HorizonCode::NodeType::GetElement };   // no elements here
		// The same list again for the drag-off menu. It walks the registry flat
		// rather than by category, so an exclusion that lives only above is one
		// you get back by dragging off a pin.
		o.dragExcluded = o.addExcluded;
		o.apiGroups = {
			"Animation.Animator", // the point of the graph
			"World.Entity",    // World.Entity.self — how it reaches the character it animates
			"Gameplay.Movement", // what that character is doing: speed, grounded, direction
			"World.Transform", // where it is and how it is turned
			"Physics.Query", // a ray under the feet, when speed and grounded aren't enough
			"Core.Math",  // turning those into the numbers a transition wants
			// NOT "Gameplay.Locomotion": those move the character, and this graph runs in
			// the animation phase — a transform write from here lands after
			// physics has already run.
		};
		return o;
	}();
	return m;
}
} // namespace

// Declared here because render() dispatches to it before the definition below.
static void drawSyncGraph(AppContext& ctx, State& st);

void render(AppContext& ctx, const std::string& assetPath, const ImVec2& pos, const ImVec2& size)
{
	State& st = stateFor(assetPath, ctx);
	HE::Ed::Help::Scope helpScope("State Machine");

	ImGui::SetNextWindowPos(pos);
	ImGui::SetNextWindowSize(size);
	ImGui::Begin("##AnimStateMachineTab", nullptr,
		ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
		ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus |
		ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

	AnimatorStateMachineAsset* asset = ctx.contentManager
		? ctx.contentManager->getAnimatorStateMachineMutable(st.assetId) : nullptr;

	// ── Toolbar ──────────────────────────────────────────────────────────────
	{
		namespace T = EditorToolbar;
		T::Bar bar;
		T::assetHeader(bar, assetPath, st.dirty);

		// The two counts that say whether the machine is worth looking at, as a
		// readout rather than a sentence — nothing here is clickable and it
		// should not pretend to be.
		char counts[64];
		std::snprintf(counts, sizeof(counts), "%zu state%s, %zu transition%s",
		              st.graph.states.size(), st.graph.states.size() == 1 ? "" : "s",
		              st.graph.transitions.size(),
		              st.graph.transitions.size() == 1 ? "" : "s");
		bar.group();
		bar.readout(T::iconLayers, counts, T::kFgDim);
		bar.endGroup();

		// The asset's two halves. Same radio pair the class editor uses for
		// Graph/Components, for the same reason: they are two views of one
		// document, not two documents.
		bar.group();
		if (bar.item("##asmmodestates", nullptr, "States", !st.showSync, true,
		             "The machine itself — states, transitions, parameters"))
			st.showSync = false;
		if (bar.item("##asmmodesync", nullptr, "Sync Graph", st.showSync, true,
		             "Runs once per frame per animated character: read it, write the parameters"))
			st.showSync = true;
		bar.endGroup();

		// The sync graph's compile verdict — only while that half is on screen
		// (the STATES half is data, there is nothing to compile).
		if (st.showSync && st.syncCompileHas)
		{
			bar.group();
			bar.readout(st.syncCompileOk ? T::iconCheck : T::iconWarning,
			            st.syncCompileMsg.c_str(),
			            st.syncCompileOk ? T::kGood : T::kBad);
			bar.endGroup();
		}

		if (!asset) bar.label("Asset could not be loaded", T::kBad);
		if (T::saveButton(bar, asset != nullptr)) saveToDisk(st, ctx);
		if (st.showSync)
		{
			bar.rightGroup(bar.labelGroupWidth({ "Compile" }));
			if (bar.item("##asmsynccompile", T::iconHammer, "Compile", false, true,
			             "Translate this sync graph to C++ the way a packaged export\n"
			             "would. Errors highlight the offending node; a clean result\n"
			             "means it ships compiled (otherwise it runs interpreted)."))
				runSyncCompileCheck(st);
			bar.endGroup();
		}
	}

	if (st.showSync)
	{
		drawSyncGraph(ctx, st);
		ImGui::End();
		return;
	}

	bool structuralEdit = false;

	// ── Left: node graph canvas (states as nodes, transitions as links) ───────
	const float rightW = 320.0f;
	const float leftW  = std::max(200.0f, ImGui::GetContentRegionAvail().x - rightW);
	ImGui::BeginChild("##asmCanvas", ImVec2(leftW, 0), ImGuiChildFlags_Borders);
	{
		const ImVec2 avail = ImGui::GetContentRegionAvail();

		GraphEditor::Model m;
		m.nodeIds = [&st] {
			std::vector<int> ids; ids.reserve(st.graph.states.size() + 1);
			ids.push_back(kAnyStateNode);
			for (const auto& s : st.graph.states) ids.push_back(s.id);
			return ids;
		};
		m.getPos = [&st](int id, float& x, float& y) {
			if (id == kAnyStateNode) { x = st.anyStatePos.x; y = st.anyStatePos.y; }
			else if (const HE::AnimationState* s = findStateById(st.graph, id)) { x = s->x; y = s->y; }
		};
		m.setPos = [&st](int id, float x, float y) {
			if (id == kAnyStateNode) st.anyStatePos = ImVec2(x, y);
			else if (HE::AnimationState* s = findStateById(st.graph, id)) { s->x = x; s->y = y; }
		};
		m.title = [&st](int id) -> std::string {
			if (id == kAnyStateNode) return "Any State";
			const HE::AnimationState* s = findStateById(st.graph, id);
			return s ? s->name : std::string();
		};
		m.headerColor = [](int id) -> ImU32 {
			return GraphEditor::categoryColor(id == kAnyStateNode ? "Flow" : "Material");
		};
		m.pins = [](int id) -> std::vector<GraphEditor::Pin> {
			// Generic control-flow pins — transitions carry no data type, just topology.
			// Any State is only ever left, so it has no way in.
			if (id == kAnyStateNode) return { { 0, "Out", IM_COL32(200, 200, 200, 255), false, true } };
			return {
				{ 0, "In",  IM_COL32(200, 200, 200, 255), true,  true },
				{ 0, "Out", IM_COL32(200, 200, 200, 255), false, true },
			};
		};
		m.links = [&st] {
			std::vector<std::array<int, 4>> ls;
			ls.reserve(st.graph.transitions.size());
			for (const auto& t : st.graph.transitions)
			{
				if ((!t.fromAnyState && !findStateById(st.graph, t.fromStateId))
				    || !findStateById(st.graph, t.toStateId))
					continue; // dangling (an end not picked yet, hand-edited) — skip, don't crash
				ls.push_back({ t.fromAnyState ? kAnyStateNode : t.fromStateId, 0, t.toStateId, 0 });
			}
			return ls;
		};
		m.connect = [&st](int outNode, int /*outPin*/, int inNode, int /*inPin*/) -> bool {
			const bool any = outNode == kAnyStateNode;
			if ((!any && !findStateById(st.graph, outNode)) || !findStateById(st.graph, inNode)) return false;
			HE::AnimationTransition t;
			t.fromAnyState = any;
			if (!any) t.fromStateId = outNode;
			t.toStateId = inNode;
			st.graph.transitions.push_back(std::move(t));
			return true;
		};
		m.removeNode = [&st](int id) {
			auto it = std::find_if(st.graph.states.begin(), st.graph.states.end(),
				[id](const HE::AnimationState& s) { return s.id == id; });
			if (it == st.graph.states.end()) return;
			const std::string name = it->name;
			st.graph.states.erase(it);
			st.graph.transitions.erase(std::remove_if(st.graph.transitions.begin(), st.graph.transitions.end(),
				[id](const HE::AnimationTransition& t) {
					return (!t.fromAnyState && t.fromStateId == id) || t.toStateId == id;
				}),
				st.graph.transitions.end());
			if (st.graph.startState == name) st.graph.startState.clear();
		};
		m.drawAddMenu = [&st]() -> int {
			int created = 0;
			if (EditorWidgets::selectable("Add State"))
			{
				int maxId = 0;
				for (const auto& s : st.graph.states) maxId = std::max(maxId, s.id);
				HE::AnimationState s;
				s.id   = maxId + 1;
				s.name = "State" + std::to_string(s.id);
				s.x    = st.geState.addMenuGraphPos.x;
				s.y    = st.geState.addMenuGraphPos.y;
				st.graph.states.push_back(s);
				created = s.id;
				ImGui::CloseCurrentPopup();
			}
			return created;
		};
		m.nodeBodyHeight = [](int id) -> float {
			return id == kAnyStateNode ? 0.0f : 74.0f; // name + loop, clip slot, blend-space slot
		};
		m.drawNodeBody = [&st, &ctx, &structuralEdit](int id, ImVec2 bodyMin, ImVec2 bodyMax, float zoom)
		{
			HE::AnimationState* s = findStateById(st.graph, id);
			if (!s) return;

			ImGui::SetCursorScreenPos(bodyMin);
			pushWidgetScale(zoom);
			const float w = (GraphEditor::kNodeW - 24.0f) * zoom;

			char nameBuf[128];
			std::snprintf(nameBuf, sizeof(nameBuf), "%s", s->name.c_str());
			ImGui::SetNextItemWidth(w * 0.66f);
			if (ImGui::InputText("##name", nameBuf, sizeof(nameBuf)))
			{
				// The start state is still a name and has to follow.
				if (st.graph.startState == s->name) st.graph.startState = nameBuf;
				s->name = nameBuf;
			}
			structuralEdit |= ImGui::IsItemDeactivatedAfterEdit();
			ImGui::SameLine();
			EditorWidgets::checkbox("Loop##st", &s->looping);
			structuralEdit |= ImGui::IsItemDeactivatedAfterEdit();

			// Clip drag-drop slot (same whole-row-is-the-drop-target pattern as
			// Material's TextureSample / ParticleGraph's Mesh/Material slots).
			ImGui::SetCursorScreenPos(ImVec2(bodyMin.x, bodyMin.y + 24.0f * zoom));
			const std::string clipState = (s->clipId == HE::UUID{}) ? std::string("(no clip)")
				: (ctx.contentManager && ctx.contentManager->assetType(s->clipId) == HE::AssetType::AnimationClip
					? std::string("clip set") : std::string("(missing)"));
			ImGui::TextDisabled("%s", clipState.c_str());
			ImGui::SetCursorScreenPos(ImVec2(bodyMin.x, bodyMin.y + 24.0f * zoom));
			ImGui::SetNextItemAllowOverlap();
			ImGui::InvisibleButton("##clipslot", ImVec2(std::max(bodyMax.x - bodyMin.x, 1.0f), 22.0f * zoom));
			EditorWidgets::helpForKey("State Machine/Clip Slot");
			// The graph's own dirty flag covers this (structuralEdit), so no world
			// snapshot — hence the drop half only, not the whole slot widget.
			if (const EditorWidgets::AssetDrop drop =
					EditorWidgets::acceptAssetDrop(ctx, HE::AssetType::AnimationClip))
			{
				s->clipId = drop.id;
				structuralEdit = true;
			}

			// A blend space instead of the clip: several clips mixed by
			// parameter. A set one WINS over the clip above, so the readout says
			// which of the two the state is actually posing from — a state
			// carrying both and quietly ignoring one is a state nobody can debug.
			ImGui::SetCursorScreenPos(ImVec2(bodyMin.x, bodyMin.y + 46.0f * zoom));
			const bool hasSpace = (s->blendSpaceId != HE::UUID{});
			const std::string spaceState = !hasSpace ? std::string("(no blend space)")
				: (ctx.contentManager && ctx.contentManager->assetType(s->blendSpaceId) == HE::AssetType::BlendSpace
					? std::string("blend space — wins over clip") : std::string("(missing)"));
			if (hasSpace) ImGui::TextUnformatted(spaceState.c_str());
			else          ImGui::TextDisabled("%s", spaceState.c_str());
			ImGui::SetCursorScreenPos(ImVec2(bodyMin.x, bodyMin.y + 46.0f * zoom));
			ImGui::SetNextItemAllowOverlap();
			ImGui::InvisibleButton("##bsslot", ImVec2(std::max(bodyMax.x - bodyMin.x, 1.0f), 22.0f * zoom));
			EditorWidgets::helpForKey("State Machine/Blend Space Slot");
			if (hasSpace && ImGui::IsItemClicked(ImGuiMouseButton_Right))
			{
				s->blendSpaceId = HE::UUID{};
				structuralEdit  = true;
			}
			if (const EditorWidgets::AssetDrop drop =
					EditorWidgets::acceptAssetDrop(ctx, HE::AssetType::BlendSpace))
			{
				s->blendSpaceId = drop.id;
				structuralEdit  = true;
			}
			popWidgetScale();
		};

		if (st.geState.viewKey.empty() && !st.relPath.empty()) st.geState.viewKey = "asm:" + st.relPath;
		const bool movingAny = st.geState.dragNode == kAnyStateNode; // read first: the release clears it
		const bool changed = GraphEditor::draw("##asm_graphcanvas", m, st.geState, avail);
		// liveEdit is the same answer mid-gesture: a node being dragged has
		// already moved. Folded in here because structuralEdit only marks the
		// graph dirty — no undo snapshot to spam. Moving the Any State node
		// changes nothing a save would write.
		if ((changed || st.geState.liveEdit) && !movingAny) structuralEdit = true;
	}
	ImGui::EndChild();

	ImGui::SameLine();

	// ── Right: transitions/params fine-editing ────────────────────────────────
	// GraphEditor links carry no inline widgets — the canvas gives topology +
	// layout, this flat list gives parameter editing (same split Forts. 49's
	// original flat Inspector UI already used).
	ImGui::BeginChild("##asmSide", ImVec2(rightW - 8.0f, 0), ImGuiChildFlags_Borders);
	{
		// This column is 312 px wide and full of things that are longer than that:
		// a transition reads "SomeLongStateName -> SomeOtherLongStateName" and the
		// note under the start-state field is a whole sentence. Without a wrap
		// position ImGui draws them straight past the right edge and clips them, so
		// the reader gets "SomeLongStateName -> SomeOth" and no sign that anything
		// was cut — the same defect as a sideways scrollbar, only quieter. The guard
		// is pushed HERE and not on the tab window because the wrap position lives on
		// the window it was pushed in: it would never reach into this child, and it
		// must never reach into the canvas child next door, where node bodies are
		// placed at computed positions and a wrap would shred the layout.
		EditorWidgets::WrapText wrap;

		ImGui::TextDisabled("Start State");
		char startBuf[64];
		std::snprintf(startBuf, sizeof(startBuf), "%s", st.graph.startState.c_str());
		ImGui::SetNextItemWidth(-1.0f);
		if (ImGui::InputText("##startState", startBuf, sizeof(startBuf)))
		{ st.graph.startState = startBuf; structuralEdit = true; }
		ImGui::TextDisabled("(empty = the first state, if any)");
		ImGui::Separator();

		if (ImGui::TreeNodeEx("Transitions##sm", ImGuiTreeNodeFlags_DefaultOpen))
		{
			// A transition row is six abbreviations: From, To, Op, Param, Thresh,
			// Duration. Its own scope, because "Duration" here is a crossfade and
			// "Duration" elsewhere is a clip length.
			HE::Ed::Help::Scope helpScope("State Machine Transitions");
			static const char* const opNames[] = { ">", "<", "==", "!=", "is set" };    // TransitionOp order
			static const char* const interruptNames[] = { "None", "Current", "Next" }; // TransitionInterruption order
			std::vector<const char*> stateNames;
			stateNames.reserve(st.graph.states.size());
			for (const auto& s : st.graph.states) stateNames.push_back(s.name.c_str());
			const int stateCount = static_cast<int>(stateNames.size());
			const auto stateIndex = [&st, stateCount](int id) {
				for (int si = 0; si < stateCount; ++si)
					if (st.graph.states[si].id == id) return si;
				return -1; // no such state: the combo shows nothing picked
			};
			ImGui::PushItemWidth(-80.0f); // room for the longest label, or "Thresh" and its remove button
			int transToDelete = -1;
			for (int i = 0; i < static_cast<int>(st.graph.transitions.size()); ++i)
			{
				auto& t = st.graph.transitions[i];
				ImGui::PushID(i);
				int fromIdx = stateIndex(t.fromStateId);
				int toIdx   = stateIndex(t.toStateId);
				ImGui::TextDisabled("%s -> %s", t.fromAnyState ? "Any State"
				                                : fromIdx < 0 ? "(none)" : stateNames[fromIdx],
				                    toIdx < 0 ? "(none)" : stateNames[toIdx]);
				if (EditorWidgets::checkbox("Any State##t", &t.fromAnyState))
				{
					// Nothing reads the source now, and collaboration keys a transition
					// by it: left in, this one would pass for that state's own.
					t.fromStateId  = 0;
					structuralEdit = true;
				}
				if (!t.fromAnyState)
				{
					if (ImGui::Combo("From##t", &fromIdx, stateNames.data(), stateCount))
					{ t.fromStateId = st.graph.states[fromIdx].id; structuralEdit = true; }
					EditorWidgets::helpForLabel("From##t");
				}
				if (ImGui::Combo("To##t", &toIdx, stateNames.data(), stateCount))
				{ t.toStateId = st.graph.states[toIdx].id; structuralEdit = true; }
				EditorWidgets::helpForLabel("To##t");
				// A new condition has nothing in it yet: draw a blank row after the
				// real ones and keep it only once something is entered. Looking at
				// the asset must not change it, and a stored condition without a
				// parameter would keep the transition from ever firing. A
				// transition waiting for its exit time needs no condition.
				HE::AnimationCondition blank;
				const int  have = static_cast<int>(t.conditions.size());
				const bool drawBlank = st.blankConditionOn == i || (have == 0 && !t.hasExitTime);
				int condToDelete = -1;
				for (int ci = 0; ci < have + (drawBlank ? 1 : 0); ++ci)
				{
					auto& c = ci == have ? blank : t.conditions[ci];
					ImGui::PushID(ci); // the blank's stays its own once it is kept, and so does the focus
					char pb[64];
					std::snprintf(pb, sizeof(pb), "%s", c.paramName.c_str());
					int opIdx = static_cast<int>(c.op);
					if (ImGui::Combo("Op##t", &opIdx, opNames, IM_ARRAYSIZE(opNames)))
					{ c.op = static_cast<HE::TransitionOp>(opIdx); structuralEdit = true; }
					EditorWidgets::helpForLabel("Op##t");
					if (ImGui::InputText("Param##t", pb, sizeof(pb))) { c.paramName = pb; structuralEdit = true; }
					EditorWidgets::helpForLabel("Param##t");
					ImGui::DragFloat("Thresh##t", &c.threshold, 0.01f, -999.0f, 999.0f, "%.2f");
					structuralEdit |= ImGui::IsItemDeactivatedAfterEdit();
					EditorWidgets::helpForLabel("Thresh##t");
					if (ci < have || st.blankConditionOn == i)
					{
						ImGui::SameLine();
						if (EditorWidgets::dangerSmallButton("\xc3\x97##c")) condToDelete = ci;
					}
					ImGui::PopID();
				}
				const HE::AnimationCondition untouched;
				if (!blank.paramName.empty() || blank.op != untouched.op
				    || blank.threshold != untouched.threshold)
				{
					t.conditions.push_back(std::move(blank));
					st.blankConditionOn = -1;
				}
				else if (condToDelete == have) st.blankConditionOn = -1;
				else if (condToDelete >= 0)
				{ t.conditions.erase(t.conditions.begin() + condToDelete); structuralEdit = true; }
				if (!drawBlank && EditorWidgets::smallButton("+ Condition##t")) st.blankConditionOn = i;

				structuralEdit |= EditorWidgets::checkbox("Has Exit Time##t", &t.hasExitTime);
				if (t.hasExitTime)
				{
					ImGui::DragFloat("Exit Time##t", &t.exitTime, 0.01f, 0.0f, 999.0f, "%.2f");
					structuralEdit |= ImGui::IsItemDeactivatedAfterEdit();
					EditorWidgets::helpForLabel("Exit Time##t");
				}
				ImGui::DragFloat("Duration##t", &t.duration, 0.01f, 0.0f, 10.0f, "%.2f s");
				structuralEdit |= ImGui::IsItemDeactivatedAfterEdit();
				EditorWidgets::helpForLabel("Duration##t");
				int interruptIdx = static_cast<int>(t.interruption);
				if (ImGui::Combo("Interruption##t", &interruptIdx, interruptNames, IM_ARRAYSIZE(interruptNames)))
				{ t.interruption = static_cast<HE::TransitionInterruption>(interruptIdx); structuralEdit = true; }
				EditorWidgets::helpForLabel("Interruption##t");
				if (EditorWidgets::dangerSmallButton("Remove##t")) transToDelete = i;
				ImGui::Separator();
				ImGui::PopID();
			}
			ImGui::PopItemWidth();
			if (transToDelete >= 0)
			{
				st.graph.transitions.erase(st.graph.transitions.begin() + transToDelete);
				st.blankConditionOn = -1; // an index into what just moved
				structuralEdit = true;
			}
			if (EditorWidgets::smallButton("+ Transition##sm")) { st.graph.transitions.push_back({}); structuralEdit = true; }
			ImGui::TreePop();
		}

		if (ImGui::TreeNodeEx("Default Params##sm", ImGuiTreeNodeFlags_None))
		{
			HE::Ed::Help::Scope helpScope("State Machine Parameters");
			static const char* const typeNames[] = { "Float", "Int", "Bool", "Trigger" }; // ParamType order
			std::string paramToDelete;
			for (auto& [k, v] : st.graph.defaultParams)
			{
				ImGui::PushID(k.c_str());
				ImGui::TextUnformatted(k.c_str());
				const auto declared = st.graph.paramTypes.find(k);
				auto type = declared == st.graph.paramTypes.end() ? HE::ParamType::Float : declared->second;
				int typeIdx = static_cast<int>(type);
				ImGui::SetNextItemWidth(90.0f);
				if (ImGui::Combo("##type", &typeIdx, typeNames, IM_ARRAYSIZE(typeNames)))
				{
					type = static_cast<HE::ParamType>(typeIdx);
					st.graph.paramTypes[k] = type;
					// The value stays a float, but one the new type can have.
					if (type == HE::ParamType::Int) v = std::round(v);
					else if (type != HE::ParamType::Float) v = v != 0.0f ? 1.0f : 0.0f;
					structuralEdit = true;
				}
				EditorWidgets::helpForKey("State Machine Parameters/Type");
				ImGui::SameLine();
				if (type == HE::ParamType::Bool || type == HE::ParamType::Trigger)
				{
					bool on = v != 0.0f;
					if (EditorWidgets::checkbox("##value", &on)) { v = on ? 1.0f : 0.0f; structuralEdit = true; }
				}
				else
				{
					const bool whole = type == HE::ParamType::Int;
					ImGui::SetNextItemWidth(-40.0f);
					if (ImGui::DragFloat("##value", &v, whole ? 0.1f : 0.01f, -999.0f, 999.0f, whole ? "%.0f" : "%.2f")
					    && whole)
						v = std::round(v); // the format rounds a drag, not a typed number
					structuralEdit |= ImGui::IsItemDeactivatedAfterEdit();
				}
				EditorWidgets::helpForKey("State Machine Parameters/Default Value");
				ImGui::SameLine();
				if (EditorWidgets::dangerSmallButton("\xc3\x97")) paramToDelete = k;
				ImGui::PopID();
			}
			if (!paramToDelete.empty())
			{
				st.graph.defaultParams.erase(paramToDelete);
				st.graph.paramTypes.erase(paramToDelete); // or loading brings it back
				structuralEdit = true;
			}
			static char s_newParamName[64] = "";
			ImGui::SetNextItemWidth(-70.0f);
			ImGui::InputText("##newParamName", s_newParamName, sizeof(s_newParamName));
			ImGui::SameLine();
			if (EditorWidgets::smallButton("+ Param") && s_newParamName[0] != '\0')
			{
				st.graph.defaultParams[s_newParamName] = 0.0f;
				s_newParamName[0] = '\0';
				structuralEdit = true;
			}
			ImGui::TreePop();
		}
	}
	ImGui::EndChild();

	if (structuralEdit) st.dirty = true;

	ImGui::End();
}

// ── The sync graph view ──────────────────────────────────────────────────────
// A HorizonCode canvas on the same shared GraphEditor every other graph editor
// uses, with the restricted palette from syncMenus(). The side column lists the
// machine's parameters — the things this graph exists to write — and the
// selected node's details.
static void drawSyncGraph(AppContext& ctx, State& st)
{
	namespace HC = HorizonCode;
	HE::Ed::Help::Scope helpScope("Sync Graph");

	bool edited = false;
	HcGraphHost::Host h;
	h.graph         = &st.syncGraph;
	h.ge            = &st.syncGe;
	h.selectedNode  = &st.syncSelected;
	h.currentGraph  = 0;
	h.content       = ctx.contentManager;
	h.menus         = &syncMenus();
	h.title         = [](const HC::Node& n){ return HcGraphHost::defaultNodeTitle(n); };
	h.onEdit        = [&edited](bool){ edited = true; };

	// A failed compile check means the export will ship this graph interpreted —
	// same line + jump the HC class tabs show under their toolbar.
	if (st.syncCompileHas && !st.syncCompileOk)
	{
		ImGui::TextColored(ImVec4(0.95f, 0.35f, 0.35f, 1.0f), "Runs interpreted.");
		if (st.syncCompileNode != 0)
		{
			ImGui::SameLine();
			if (EditorWidgets::smallButton("Show node"))
				if (const HC::Node* n = st.syncGraph.findNode(st.syncCompileNode))
				{
					st.syncSelected     = n->id;
					st.syncGe.focusNode = n->id;
					st.syncGe.selected  = n->id;
				}
		}
	}

	const float rightW = 300.0f;
	const float leftW  = std::max(200.0f, ImGui::GetContentRegionAvail().x - rightW);

	ImGui::BeginChild("##asmSyncCanvas", ImVec2(leftW, 0), ImGuiChildFlags_Borders);
	{
		GraphEditor::Model model = HcGraphHost::buildModel(h);
		model.drawAddMenu = [&st, &h]() -> int {
			int created = 0;
			const std::string q = HcGraphHost::beginAddMenu();
			// The one event this graph has. Not a catalog, because there is
			// nothing else to pick: a sync graph is called once a frame, and
			// this is that call.
			if (q.empty() || HcGraphHost::lower("Update").find(q) != std::string::npos)
			{
				ImGui::TextDisabled("Events");
				const bool used = [&]{
					for (const auto& n : st.syncGraph.nodes)
						if (n.type == HC::NodeType::Event && n.s == "Update") return true;
					return false;
				}();
				if (HcEditorUtil::searchMenuItem("Update", used))
				{
					const int id = HcGraphHost::addNode(st.syncGraph, HC::NodeType::Event,
					                                    st.syncGe.addMenuGraphPos, 0);
					HC::Node* n = st.syncGraph.findNode(id);
					n->s = "Update";
					n->hasArg = true; n->propType = HC::PinType::Float;   // dt
					created = id;
					ImGui::CloseCurrentPopup();
				}
				if (used) { ImGui::SameLine(); ImGui::TextDisabled("(added)"); }
				ImGui::Spacing();
			}
			if (const int id = HcGraphHost::drawAddMenuTail(h, q)) created = id;
			HcGraphHost::endAddMenu();
			return created;
		};

		// The canvas owns the selection while it draws; the details column reads
		// the host's copy. Without handing it over in both directions the panel
		// keeps showing "select a node" no matter what is selected — which is
		// how a Cast ends up with no way to pick its target.
		st.syncGe.selected = st.syncSelected;
		const ImVec2 canvasOrigin = ImGui::GetCursorScreenPos();
		const ImVec2 avail = ImGui::GetContentRegionAvail();
		if (GraphEditor::draw("##asmSyncGe", model, st.syncGe, avail) || st.syncGe.liveEdit)
			edited = true;
		st.syncSelected = st.syncGe.selected;
		// Clipboard + duplicate shortcuts AND the popup the G / Shift+G / E
		// quick-picks open — buildModel registers those keys unconditionally,
		// so without this the picker request would sit unanswered in this
		// window's popup stack (and Ctrl+C/X/V/D would silently do nothing).
		HcGraphHost::handleGraphKeys(h, canvasOrigin, avail);
	}
	ImGui::EndChild();

	ImGui::SameLine();
	ImGui::BeginChild("##asmSyncSide", ImVec2(0, 0), ImGuiChildFlags_Borders);
	{
		ImGui::TextDisabled("%s", "Runs once per frame, for every character this");
		ImGui::TextDisabled("%s", "machine animates. Reach the character with");
		ImGui::TextDisabled("%s", "Get Owning Entity — never \"the player\", or the");
		ImGui::TextDisabled("%s", "same machine animates an NPC with the");
		ImGui::TextDisabled("%s", "player's numbers.");
		ImGui::Separator();

		// The parameters, so the names this graph has to write are in front of
		// you while you write them. Authored on the States side; listed here.
		if (ImGui::CollapsingHeader("Parameters", ImGuiTreeNodeFlags_DefaultOpen))
		{
			if (st.graph.defaultParams.empty())
				ImGui::TextDisabled("None declared — add them under States.");
			for (const auto& [name, value] : st.graph.defaultParams)
				ImGui::BulletText("%s  (default %.3g)", name.c_str(), value);
		}
		ImGui::Separator();

		if (HC::Node* n = st.syncGraph.findNode(st.syncSelected))
		{
			ImGui::TextUnformatted(HcGraphHost::defaultNodeTitle(*n).c_str());
			ImGui::Separator();
			// Covers the Cast target picker, every literal, Get/Set Variable and
			// the engine-call rows. The Event node is not among them — every
			// other frontend picks its event from a catalog, and this graph has
			// exactly one, so there is nothing to choose.
			if (!HcGraphHost::drawCommonNodeDetails(h, *n) &&
			    n->type == HC::NodeType::Event)
				ImGui::TextDisabled("%s",
					"Fires once per frame for every character this\n"
					"machine animates. Delta Time is the seconds\n"
					"since the last frame.");
		}
		else ImGui::TextDisabled("Select a node.");
	}
	ImGui::EndChild();

	if (edited) st.dirty = true;
}

} // namespace AnimatorStateMachineEditorPanel
