#include "MaterialEditorPanel.h"
#include "EditorToolbar.h"   // shared toolbar strip
#include "EditorTheme.h"     // brand palette (labels, the mesh-load bar)
#include "EditorApplication.h"                 // AppContext
#include "EditorAssetTypeCache.h"               // shared, invalidatable path → AssetType sniff
#include "AssetThumbnailCache.h"                // Content-Browser tile, re-rendered on save
#include "EditorPanelState.h"                   // shared per-tab state map + lazy asset open
#include "EditorHelp.h"                         // "Material Node/<label>" scopes for the tooltips
#include "EditorWidgets.h"                      // shared Content-Browser drop resolution
#include "EditorInput.h"            // pointer-device grammar (trackpad swipe vs mouse wheel)
#include "GraphEditor.h"                        // shared node-graph canvas frontend
#include "HcEditorUtil.h"                       // asset dropdowns (texture picker)
#include <MaterialGraph/MaterialGraph.h>
#include <MaterialGraph/MatCpuEval.h>
#include <HorizonScene/SceneSystems.h>          // who else references a mesh (scene refs)
#include <material/MaterialShaderLibrary.h> // inline compile check (canvas error banner)
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <Types/Enums.h>
#include <Diagnostics/Logger.h>
#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace
{
using HE::MaterialGraph;
using HE::MatGraphNode;
using HE::MatNodeDesc;
using HE::MatNodeType;
using HE::MatPinType;

// ── Per-material editor state (session-persistent, keyed by asset path) ────────
struct State
{
	MaterialGraph graph;
	// Last state the peers have seen — see CollabDocSync.
	CollabDocSync::DocMirror collabMirror;
	// A peer's delta batch patched `graph`. The generated shader, parameter block and
	// texture list in the live MaterialAsset are derived from it and are what the
	// scene and the preview draw, so the next render() regenerates them (without the
	// dirty mark: the edit is the peer's to save). The batch lands outside render(),
	// where there is no AppContext to regenerate with.
	bool          peerEdited = false;
	HE::UUID      materialId{};
	bool          loaded  = false;
	bool          dirty   = false;   // unsaved-to-disk graph edits
	// Shared node-graph canvas state (pan/zoom/selection/drag/box-select). The component
	// owns it; the host keeps one per material and adapts its graph through a Model.
	GraphEditor::State geState;
	int           viewMode = 0;      // right pane: 0 = graph canvas, 1 = generated shader code
	// Preview orbit camera (drag to rotate, wheel to zoom). Re-rendered only when the
	// camera, size, or material changes — the returned texture handle is reused otherwise.
	float         previewYaw = 0.6f, previewPitch = 0.35f, previewDist = 3.1f;
	void*         previewTex   = nullptr;
	bool          previewDirty = true;
	// The shader the preview last drew reads the engine clock (Time, Panner, Wind
	// Sway, the water's waves). Such a preview is stale one frame after it was drawn,
	// so it stays dirty and re-renders every frame; every other material keeps the
	// draw-on-change rule and costs nothing while it sits still. Set from the very
	// source handed to the renderer, so a per-node preview of a node that does not
	// touch the clock stops redrawing even when the material as a whole does.
	bool          previewAnimated = false;
	int           previewPx    = 0;
	int           previewShape = 0;  // 0 sphere / 1 cube / 2 plane (RenderMaterialPreview)
	// Preview subject: a built-in primitive (previewShape) or ANY static mesh from the
	// project / engine content. The id is what the renderer draws; path+label exist so
	// the picker can show the pick and re-resolve it without another content scan.
	HE::UUID      previewMeshId{};
	std::string   previewMeshPath, previewMeshLabel;
	// True when THIS preview is what pulled the mesh into memory (it was not
	// resident when picked). Only then is the preview allowed to drop it again —
	// an asset the scene or another tab was already using is none of our business.
	bool          previewMeshOwned = false;
	// A picked mesh is streamed in the background — a hundred-megabyte asset must not
	// freeze the editor mid-frame. While this path is set the preview box shows the
	// read progress instead of guessing.
	std::string   pendingMeshPath, pendingMeshLabel;
	double        pendingMeshStart = 0.0; // ImGui::GetTime() when the load was kicked off
	// Heavy pick awaiting confirmation (see kHeavyMeshBytes).
	std::string   confirmMeshPath, confirmMeshLabel;
	std::uint64_t confirmMeshBytes = 0;
	int           previewNodeId = 0; // 0 = whole material; else preview THAT node's output, unlit
	HE::UUID      fnPreviewMatId{};  // function tabs: lazily registered scratch material that
	                                 // wraps this function in a FunctionCall for the preview
	int           editingComment = 0;// comment id whose title is in edit mode (0 = none)
	std::string   compileLog;        // last cross-compile error ("" = ok) → inline banner
	std::string   complexity;        // "~N ALU · M tex" estimate of the generated shader
	// Material INSTANCE tabs (parentMaterialPath set): no canvas — an override panel.
	bool          isInstance = false;
	std::vector<std::pair<std::string, bool>> parentSwitches; // parent's static switches (name, default)
	// Undo/redo: JSON snapshots of the whole graph (incl. comments). undoPos indexes the
	// snapshot the canvas currently shows; edits truncate the redo tail.
	std::vector<std::string> undo;
	int           undoPos = -1;
	std::string lastGlsl;            // generated fragment (debug view)
	std::string name;                // filename for the header
	bool        isFunction = false;  // editing a MaterialFunction asset (FnInput/FnOutput mode)
	std::string relPath;             // content-root-relative path of this asset
	// Advanced Shader Effects off: whether the software renderer can run this
	// graph, re-asked whenever the graph's JSON changes (cpuCheckJson).
	std::string cpuCheckJson;
	std::string cpuCheckError;       // empty = every node runs on the CPU
};
AssetPanelState<State> s_states;

// Cache of loaded material-FUNCTION graphs, keyed by content-relative path. Backs both
// the codegen loader and the dynamic pins of FunctionCall nodes. Invalidated when a
// function is saved in this editor.
std::map<std::string, HE::MaterialGraph> s_fnGraphCache;

const HE::MaterialGraph* loadFunctionGraph(AppContext& ctx, const std::string& relPath)
{
	if (relPath.empty() || !ctx.contentManager) return nullptr;
	if (auto it = s_fnGraphCache.find(relPath); it != s_fnGraphCache.end()) return &it->second;
	const HE::UUID id = ctx.contentManager->loadAsset(relPath);
	const MaterialFunctionAsset* fn = ctx.contentManager->getMaterialFunction(id);
	if (!fn) return nullptr;
	HE::MaterialGraph g;
	if (!fn->nodeGraphJson.empty() && !HE::materialGraphFromJson(fn->nodeGraphJson, g))
		return nullptr;
	return &(s_fnGraphCache[relPath] = std::move(g));
}

// Advanced Shader Effects off: the project ships on the software renderer,
// which runs a widget material's graph itself (HE::MatCpuProgram) and knows
// only the widget node set. The add menu offers exactly that set, and the
// toolbar says whether the graph as it stands runs there.
bool cpuNodesOnly(AppContext& ctx)
{
	// The export's rule (BackendRules::forExport): only an APPLICATION with the
	// switch off ships the software renderer; a game always has a GPU one.
	return ctx.projectManager && ctx.projectManager->currentProject().appProject &&
	       !ctx.projectManager->currentProject().advancedShaderEffects;
}

// Why the software renderer cannot run this graph, or "" when it can. A
// function is asked node by node (it has no Output to compile from).
std::string cpuRefusal(const State& st, AppContext& ctx)
{
	if (st.isFunction)
	{
		for (const MatGraphNode& n : st.graph.nodes)
			if (!HE::matCpuSupports(n.type)) return HE::matNodeDesc(n.type).name;
		return {};
	}
	HE::MatCpuProgram program;
	std::string error;
	const HE::MatFunctionLoader loader = [&ctx](const std::string& path) { return loadFunctionGraph(ctx, path); };
	return program.compile(st.graph, loader, nullptr, &error) ? std::string() : error;
}

// Node width used to size the inline value widgets (kept in sync with the shared
// canvas' GraphEditor::kNodeW). The canvas' pin/title/row metrics come from GraphEditor.
constexpr float kNodeW = 172.0f;

ImU32 categoryColor(const char* cat)
{
	const std::string_view c = cat;
	if (c == "Material") return IM_COL32(140,  60,  60, 255);
	if (c == "Input")    return IM_COL32( 60, 100, 140, 255);
	if (c == "Constant") return IM_COL32( 60, 120, 130, 255);
	if (c == "Landscape") return IM_COL32( 70, 130,  70, 255);
	if (c == "Math")     return IM_COL32( 60, 120,  80, 255);
	if (c == "Texture")    return IM_COL32(120,  90, 150, 255);
	if (c == "Parameter")  return IM_COL32(160, 110,  50, 255);
	if (c == "Procedural") return IM_COL32( 90, 130, 130, 255);
	if (c == "Channels")   return IM_COL32( 90,  90, 130, 255);
	if (c == "Function")   return IM_COL32(150,  70, 110, 255);
	return IM_COL32(110, 110,  70, 255); // Shading & misc
}

ImU32 pinColor(MatPinType t)
{
	switch (t)
	{
		case MatPinType::Float: return IM_COL32(160, 200, 120, 255);
		case MatPinType::Vec2:  return IM_COL32(120, 190, 200, 255);
		case MatPinType::Vec3:  return IM_COL32(230, 200, 110, 255);
		case MatPinType::Vec4:  return IM_COL32(235, 140, 180, 255);
	}
	return IM_COL32_WHITE;
}

// Rough cost estimate of a generated fragment: statements in main() plus weighted
// texture/noise calls. Not a profiler — a relative gauge so authors see when a graph
// change makes the shader meaningfully heavier.
std::string estimateComplexity(const std::string& glsl)
{
	const size_t mainPos = glsl.find("void main()");
	const std::string body = mainPos == std::string::npos ? glsl : glsl.substr(mainPos);
	auto count = [](const std::string& hay, const char* needle)
	{
		size_t c = 0, pos = 0; const size_t len = std::strlen(needle);
		while ((pos = hay.find(needle, pos)) != std::string::npos) { ++c; pos += len; }
		return c;
	};
	const size_t ops   = count(body, ";");
	const size_t tex   = count(body, "texture(");
	const size_t fbm   = count(body, "heFbm(") + count(body, "heFbm3(") + count(body, "heFbmI(");
	const size_t noise = count(body, "heValueNoise(") + count(body, "heValueNoise3(");
	const size_t alu   = ops + tex * 8 + fbm * 24 + noise * 6;
	char buf[96];
	if (fbm + noise)
		std::snprintf(buf, sizeof buf, "~%zu ALU · %zu tex · %zu noise", alu, tex, fbm + noise);
	else
		std::snprintf(buf, sizeof buf, "~%zu ALU · %zu tex", alu, tex);
	return buf;
}

// Regenerate the shader from the graph and push it into the live MaterialAsset. The
// renderers re-resolve the material's shader every frame (pipeline cached per source
// hash), so the scene updates immediately; Save persists to disk.
//
// This half does NOT mark the tab dirty: a collaborator's edit runs through it too
// (see State::peerEdited), and a "*" on a tab someone else holds would claim the
// asset's lock and offer an unsaveable save at quit. applyToMaterial is the local edit.
void regenerateMaterial(State& st, AppContext& ctx)
{
	if (!ctx.contentManager) return;
	if (st.isFunction)
	{
		// Functions carry only their graph. Saving invalidates the pin/codegen cache so
		// open materials pick up the new interface on their next regenerate.
		if (MaterialFunctionAsset* fn = ctx.contentManager->getMaterialFunctionMutable(st.materialId))
		{
			fn->nodeGraphJson = HE::materialGraphToJson(st.graph);
			s_fnGraphCache.erase(st.relPath);
		}
		return;
	}
	MaterialAsset* mat = ctx.contentManager->getMaterialMutable(st.materialId);
	if (!mat) return;
	HE::MatFunctionLoader loader = [&ctx](const std::string& path)
	{ return loadFunctionGraph(ctx, path); };
	HE::MatShaderGen gen = HE::generateFragment(st.graph, loader);
	st.lastGlsl = gen.glsl;
	mat->customShaderFragGlsl = st.lastGlsl;
	mat->customShaderGBufGlsl = gen.glslGBuffer; // deferred MRT variant, same graph
	mat->nodeGraphJson        = HE::materialGraphToJson(st.graph);
	mat->shaderParamData.clear();
	mat->graphParamNames.clear();
	mat->graphParamTypes.clear();
	mat->graphParamMinMax.clear();
	mat->graphParamGroups.clear();
	mat->graphParamTooltips.clear();
	for (const auto& slot : gen.params)
	{
		mat->shaderParamData.insert(mat->shaderParamData.end(),
		                            slot.value, slot.value + 4);
		mat->graphParamNames.push_back(slot.name); // parallel to slots → runtime setMaterialParam
		mat->graphParamTypes.push_back(static_cast<uint8_t>(slot.kind)); // typed editors
		mat->graphParamMinMax.insert(mat->graphParamMinMax.end(), { slot.minV, slot.maxV });
		mat->graphParamGroups.push_back(slot.group);
		mat->graphParamTooltips.push_back(slot.tooltip);
	}
	// Project textures the graph samples, in slot order (heTexP0..) — the renderer
	// binds these on loose materials; packing bakes them to graphTextureIds (MTLU).
	mat->graphTexturePaths = gen.textures;
	mat->graphLayerNames   = gen.layerNames;   // landscape paint layers
	mat->foliageSetId      = gen.foliageSetId; // landscape foliage set (metadata node)
	mat->blendMode            = gen.blendMode;
	mat->domain               = gen.domain;
	mat->customShaderVertGlsl = gen.vertexBody; // WPO vertex body ("" = standard vertex)
	mat->customShaderDispGlsl = gen.displacementBody;
	st.complexity = estimateComplexity(st.lastGlsl);
	// Live master→variants propagation: re-derive every loaded instance of this material.
	ctx.contentManager->syncMaterialInstancesOf(st.relPath);

	// Inline error check: cross-compile the fresh GLSL (Metal target — host-independent,
	// pure codegen) and keep the log for the canvas banner. The library caches results by
	// hash, so unchanged sources cost nothing. The renderers fall back to magenta on a
	// broken shader; this tells the user WHY instead of leaving them guessing.
	static HE::MaterialShaderLibrary s_checkLib;
	const auto& chk = s_checkLib.fragment(std::hash<std::string>{}(st.lastGlsl),
	                                      st.lastGlsl, HE::MaterialShaderLibrary::Backend::Metal);
	st.compileLog = chk.ok ? std::string() : chk.log;
	// The Displacement pin's domain stage compiles on its own (scope "ds"), so a
	// graph can be fine as a fragment and still fail there. SPIR-V is plain glslang,
	// so this runs on a Metal editor too, where the stage itself never draws.
	if (!gen.displacementBody.empty())
	{
		const auto& ds = s_checkLib.tessEval(std::hash<std::string>{}(gen.displacementBody),
		                                     gen.displacementBody,
		                                     HE::MaterialShaderLibrary::Backend::SpirV);
		if (!ds.ok)
			st.compileLog += (st.compileLog.empty() ? "" : "\n") + std::string("Displacement: ") + ds.log;
	}
}

void applyToMaterial(State& st, AppContext& ctx)
{
	if (!ctx.contentManager) return;
	const bool hasAsset = st.isFunction
		? ctx.contentManager->getMaterialFunction(st.materialId) != nullptr
		: ctx.contentManager->getMaterial(st.materialId) != nullptr;
	regenerateMaterial(st, ctx);
	if (hasAsset) st.dirty = true;
}

// Someone else's edit is not on our undo stack (the same rule the scene's transforms
// follow, docs/networking-layer-design.md). Left there, the snapshots from before it
// stay reachable: Ctrl+Z restores one, and the first diff after this editor takes the
// lock sends it out, reverting the peer's work for everyone. The current graph becomes
// the floor instead; stateFor seeds it again after a reload.
void dropUndoHistory(State& st)
{
	st.undo.clear();
	st.undoPos = -1;
}

// Persist this tab's asset. The header's Save button AND the close/quit prompt's
// "Save All" both come through here, so the two can never drift apart.
bool saveToDisk(State& st, AppContext& ctx, const std::string& assetPath)
{
	if (!ctx.contentManager) return false;
	// Instances have no graph — their state is already live on the asset; masters
	// regenerate first so the saved file always matches the canvas.
	if (!st.isInstance) applyToMaterial(st, ctx);
	// A master's GI-hit colours (approx*) are derived only by the manager's own
	// codegen, which a save used to reach through its own hot reload. A save is no
	// longer re-read (CORE-204), so derive them here — before the write, so the
	// file carries them too — and pass them on to the loaded instances.
	if (!st.isInstance && !st.isFunction)
	{
		ctx.contentManager->regenerateMaterialFromGraph(st.materialId);
		ctx.contentManager->syncMaterialInstancesOf(st.relPath);
	}
	RuntimeAsset* toSave = st.isFunction
		? static_cast<RuntimeAsset*>(ctx.contentManager->getMaterialFunctionMutable(st.materialId))
		: static_cast<RuntimeAsset*>(ctx.contentManager->getMaterialMutable(st.materialId));
	if (!toSave || !ctx.contentManager->saveAsset(*toSave)) return false;
	st.dirty = false;
	// The Content Browser tile is now a picture of the PREVIOUS graph. Its own
	// staleness poll would catch this within a second or two; dropping it here
	// makes the grid update the moment the save lands.
	AssetThumbnailCache::invalidate(assetPath);
	HE_LOG_INFO(Editor, "%s",
		("MaterialEditor: saved '" + st.name + "'").c_str());
	return true;
}

// ── Undo/redo (JSON snapshots — cheap at graph scale, and reuses the asset codec) ──
constexpr size_t kUndoCap = 64;

void pushUndo(State& st)
{
	const std::string snap = HE::materialGraphToJson(st.graph);
	if (st.undoPos >= 0 && st.undoPos < (int)st.undo.size() && st.undo[st.undoPos] == snap)
		return; // no-op edit → don't spam the stack
	st.undo.resize(st.undoPos + 1); // drop the redo tail
	st.undo.push_back(snap);
	if (st.undo.size() > kUndoCap) st.undo.erase(st.undo.begin());
	st.undoPos = (int)st.undo.size() - 1;
}

bool restoreSnapshot(State& st, int pos)
{
	if (pos < 0 || pos >= (int)st.undo.size()) return false;
	HE::MaterialGraph g;
	if (!HE::materialGraphFromJson(st.undo[pos], g)) return false;
	st.graph  = std::move(g);
	st.undoPos = pos;
	// Prune references to nodes that no longer exist in this snapshot.
	auto& sel = st.geState.selection;
	sel.erase(std::remove_if(sel.begin(), sel.end(),
		[&](int id){ return st.graph.findNode(id) == nullptr; }), sel.end());
	if (st.geState.selected && !st.graph.findNode(st.geState.selected)) st.geState.selected = 0;
	if (st.previewNodeId && !st.graph.findNode(st.previewNodeId)) st.previewNodeId = 0;
	return true;
}

// ── Node clipboard (process-wide → copy/paste works ACROSS material tabs) ──────────
std::string s_matClipboard;

// One-shot open-asset request (double-clicked Material Function node → its editor tab).
std::string s_openAssetRequest;

// Selected nodes + the links fully inside the selection, as graph JSON. Interface
// nodes are excluded: Output/FnOutput are singletons, FnInput defines a function's
// signature — duplicating either would corrupt the target graph.
std::string serializeSelection(const State& st)
{
	HE::MaterialGraph tmp;
	for (int id : st.geState.selection)
		if (const MatGraphNode* n = st.graph.findNode(id))
			if (n->type != MatNodeType::Output && n->type != MatNodeType::FnOutput &&
			    n->type != MatNodeType::FnInput)
				tmp.nodes.push_back(*n);
	if (tmp.nodes.empty()) return {};
	std::unordered_set<int> selIds;
	for (const auto& n : tmp.nodes) selIds.insert(n.id);
	for (const auto& l : st.graph.links)
		if (selIds.count(l.srcNode) && selIds.count(l.dstNode)) tmp.links.push_back(l);
	return HE::materialGraphToJson(tmp);
}

// Paste `payload` into st.graph with FRESH ids, the group's top-left at (atX, atY).
// The pasted nodes become the new selection. Returns false on empty/invalid payload.
bool pasteInto(State& st, const std::string& payload, float atX, float atY)
{
	HE::MaterialGraph tmp;
	if (payload.empty() || !HE::materialGraphFromJson(payload, tmp) || tmp.nodes.empty())
		return false;
	float mnx = FLT_MAX, mny = FLT_MAX;
	for (const auto& n : tmp.nodes) { mnx = std::min(mnx, n.x); mny = std::min(mny, n.y); }
	std::map<int, int> remap;
	auto& sel = st.geState.selection;
	sel.clear();
	for (const auto& n : tmp.nodes)
	{
		MatGraphNode c = n;
		c.id = st.graph.nextId++;
		c.x  = n.x - mnx + atX;
		c.y  = n.y - mny + atY;
		remap[n.id] = c.id;
		sel.push_back(c.id);
		st.graph.nodes.push_back(std::move(c));
	}
	for (const auto& l : tmp.links)
		st.graph.links.push_back({ remap[l.srcNode], l.srcPin, remap[l.dstNode], l.dstPin });
	st.geState.selected = sel.empty() ? 0 : sel.front();
	return true;
}

// Function tabs: edit the function's INTERFACE — its FnInput/FnOutput nodes — as one
// list (rename, retype, add, remove) instead of hunting nodes on the canvas. The order
// shown matches the call-node pin order (sorted by node id, same as matFunctionPins).
bool drawFunctionInterfacePanel(MaterialGraph& g)
{
	bool committed = false;
	static const char* kTypes[] = { "Float", "Vec2", "Vec3", "Vec4" };
	int removeId = 0;

	auto section = [&](const char* title, MatNodeType type, const char* addLabel,
	                   const char* namePrefix)
	{
		ImGui::TextDisabled("%s", title);
		ImGui::Separator();
		std::vector<MatGraphNode*> rows;
		for (auto& n : g.nodes) if (n.type == type) rows.push_back(&n);
		std::sort(rows.begin(), rows.end(),
		          [](const MatGraphNode* a, const MatGraphNode* b){ return a->id < b->id; });
		for (MatGraphNode* n : rows)
		{
			ImGui::PushID(n->id);
			ImGui::SetNextItemWidth(118.0f);
			ImGui::InputText("##nm", &n->s);
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			ImGui::SameLine();
			int t = std::clamp(static_cast<int>(n->p[0]), 0, 3);
			ImGui::SetNextItemWidth(66.0f);
			if (ImGui::Combo("##ty", &t, kTypes, 4)) { n->p[0] = (float)t; committed = true; }
			ImGui::SameLine();
			// The number a CALLER's pin takes when nothing is wired to it — the
			// difference between an effect that works the moment it is dropped in
			// and one that has to be wired up before it shows anything. Inputs
			// only: an output has no caller-side pin to fall back to.
			if (type == MatNodeType::FnInput)
			{
				ImGui::SetNextItemWidth(58.0f);
				if (ImGui::DragFloat("##def", &n->p[1], 0.05f))
					n->p[2] = 1.0f;  // touching it is what declares one (see FnInput)
				committed |= ImGui::IsItemDeactivatedAfterEdit();
				EditorWidgets::helpForKey("Material Function/Default");
				ImGui::SameLine();
			}
			// A function needs at least one output; inputs may go to zero.
			const bool lastOutput = type == MatNodeType::FnOutput && rows.size() <= 1;
			ImGui::BeginDisabled(lastOutput);
			if (EditorWidgets::dangerSmallButton("\xc3\x97")) removeId = n->id;
			ImGui::EndDisabled();
			ImGui::PopID();
		}
		if (ImGui::SmallButton(addLabel))
		{
			// Drop the new node below the lowest sibling so it lands visibly on canvas.
			float y = 40.0f; const float x = type == MatNodeType::FnInput ? 40.0f : 420.0f;
			for (const MatGraphNode* n : rows) y = std::max(y, n->y + 90.0f);
			const int id = g.addNode(type, x, y);
			g.findNode(id)->s = std::string(namePrefix) + std::to_string(rows.size() + 1);
			committed = true;
		}
	};

	section("Inputs",  MatNodeType::FnInput,  "+ Add Input",  "In");
	ImGui::Spacing(); ImGui::Spacing();
	section("Outputs", MatNodeType::FnOutput, "+ Add Output", "Out");

	if (removeId != 0) { g.removeNode(removeId); committed = true; }
	return committed;
}

State& stateFor(const std::string& path, AppContext& ctx)
{
	State& st = s_states[path];
	if (st.loaded || !ctx.contentManager) return st;

	st.materialId = openPanelAsset(ctx, path, st.name, st.relPath);
	st.isFunction = ctx.contentManager->assetType(st.materialId) == HE::AssetType::MaterialFunction;

	if (st.isFunction)
	{
		const MaterialFunctionAsset* fn = ctx.contentManager->getMaterialFunction(st.materialId);
		if (!fn || fn->nodeGraphJson.empty() ||
		    !HE::materialGraphFromJson(fn->nodeGraphJson, st.graph))
			st.graph = MaterialGraph::makeDefaultFunction();
	}
	else
	{
		const MaterialAsset* mat = ctx.contentManager->getMaterial(st.materialId);
		if (mat && !mat->parentMaterialPath.empty())
		{
			// Material INSTANCE: no graph of its own — the tab becomes an override
			// panel. Cache the parent's static switches for the switch section.
			st.isInstance = true;
			st.lastGlsl   = mat->customShaderFragGlsl;
			// Cleared first: a reload (a collaborator's save) comes back through here
			// with the State kept, and appending again doubled every switch row.
			st.parentSwitches.clear();
			const HE::UUID pid = ctx.contentManager->loadAsset(mat->parentMaterialPath);
			if (const MaterialAsset* par = ctx.contentManager->getMaterial(pid))
			{
				HE::MaterialGraph pg;
				if (!par->nodeGraphJson.empty() && HE::materialGraphFromJson(par->nodeGraphJson, pg))
					for (const auto& n : pg.nodes)
						if (n.type == MatNodeType::StaticSwitch)
							st.parentSwitches.push_back({
								n.s.empty() ? ("switch_" + std::to_string(n.id)) : n.s,
								n.p[0] > 0.5f });
			}
		}
		else if (!mat || mat->nodeGraphJson.empty() ||
		    !HE::materialGraphFromJson(mat->nodeGraphJson, st.graph))
		{
			// No graph yet (fresh material, or one with only a hand-written shader):
			// start from the default. Nothing is written until the first edit.
			st.graph = MaterialGraph::makeDefault();
			// On the software renderer a material is a widget's: User Interface,
			// unlit — the domain the CPU runs.
			if (cpuNodesOnly(ctx))
				for (MatGraphNode& n : st.graph.nodes)
					if (n.type == MatNodeType::Output)
					{
						n.p[0] = 0.0f;
						n.p[3] = static_cast<float>(HE::MatDomain::UserInterface);
					}
		}
		if (!st.isInstance) st.lastGlsl = HE::generateFragmentGlsl(st.graph);
	}
	st.loaded = true;
	pushUndo(st); // seed the undo stack with the as-loaded state (undo floor)
	return st;
}

// Scale embedded ImGui widgets to the canvas zoom. Font scale alone is not enough —
// FramePadding/spacing/grab are in pixels and would keep full size, making widgets
// overflow the shrunken node box; scale those too so a node's widgets track its box.
// The one copy lives with the canvas that defines the zoom.
using GraphEditor::pushWidgetScale;
using GraphEditor::popWidgetScale;

// A parameter's NAME in the side panel: editable, but drawn as the label it is.
// A framed box per name read as one more button beside the real ones.
static void paramNameField(std::string& name)
{
	ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
	ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, ImGui::GetStyle().FramePadding.y));
	ImGui::InputText("##name", &name);
	ImGui::PopStyleVar();
	ImGui::PopStyleColor();
}

// Small square glyph buttons for a parameter row: "more" (three dots, the
// metadata popup) and a "?" mark that only carries a tooltip. The text ".." and
// "(?)" they replace read as stray punctuation after the value.
static bool paramGlyph(const char* id, bool help)
{
	const float  h = ImGui::GetFrameHeight();
	const ImVec2 size(h, h);
	const bool   pressed = help ? (ImGui::Dummy(size), false) : ImGui::InvisibleButton(id, size);
	const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
	const ImVec2 c((a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f);
	const bool   hov = ImGui::IsItemHovered();
	ImDrawList*  dl = ImGui::GetWindowDrawList();
	const ImU32  fg = ImGui::GetColorU32(hov ? ImGuiCol_Text : ImGuiCol_TextDisabled);
	if (help)
	{
		const float r = h * 0.30f;
		dl->AddCircle(c, r, fg, 0, 1.4f);
		const ImVec2 ts = ImGui::CalcTextSize("?");
		const float  fs = ImGui::GetFontSize() * 0.8f;
		dl->AddText(ImGui::GetFont(), fs, ImVec2(c.x - ts.x * 0.4f, c.y - fs * 0.5f), fg, "?");
	}
	else
	{
		if (hov) dl->AddRectFilled(a, b, ImGui::GetColorU32(ImGuiCol_ButtonHovered), ImGui::GetStyle().FrameRounding);
		for (int k = -1; k <= 1; ++k)
			dl->AddCircleFilled(ImVec2(c.x + k * h * 0.2f, c.y), 1.6f, fg);
	}
	return pressed;
}

// Inline parameter widgets for a node; returns true when an edit was COMMITTED
// (deactivated-after-edit), so constant drags don't rebuild the pipeline every frame.
// `scale` = canvas zoom, so the fixed widget widths track the scaled node box.
// `drawName` = draw the name/label field (true in the side panel); the canvas passes
// false because the name is edited in the node's colored header instead.
// `g` is the owning graph — needed only by nodes whose PIN COUNT is editable here
// (Landscape Layer Blend), so removing a layer can drop the links on pins that
// stop existing. Null is fine for every other node type.
bool nodeParamWidgets(MatGraphNode& n, float scale = 1.0f, bool drawName = true,
                      HE::MaterialGraph* g = nullptr)
{
	// These are the values printed ON a node, so they get the shortest labels in
	// the editor: "Pow", "Off", "Tile". Hovering one is the only way to find out
	// what it means, which is what the entries under this scope are for. The
	// lookups sit AFTER each `committed = …` line, because the queue reads the
	// last submitted item and the undo tracking reads the same one.
	HE::Ed::Help::Scope helpScope("Material Node");

	bool committed = false;
	switch (n.type)
	{
		case MatNodeType::ConstFloat:
			ImGui::SetNextItemWidth((kNodeW - 24.0f) * scale);
			ImGui::DragFloat("##v", &n.p[0], 0.01f);
			committed = ImGui::IsItemDeactivatedAfterEdit();
			break;
		case MatNodeType::ConstColor:
			ImGui::SetNextItemWidth((kNodeW - 24.0f) * scale);
			ImGui::ColorEdit3("##c", n.p, ImGuiColorEditFlags_Float);
			committed = ImGui::IsItemDeactivatedAfterEdit();
			break;
		case MatNodeType::Fresnel:
			ImGui::SetNextItemWidth((kNodeW - 60.0f) * scale);
			ImGui::DragFloat("Pow", &n.p[0], 0.05f, 0.01f, 16.0f);
			committed = ImGui::IsItemDeactivatedAfterEdit();
			EditorWidgets::helpForLabel("Pow");
			break;
		case MatNodeType::ConstVec2:
			ImGui::SetNextItemWidth((kNodeW - 24.0f) * scale);
			ImGui::DragFloat2("##v2", n.p, 0.01f);
			committed = ImGui::IsItemDeactivatedAfterEdit();
			break;
		case MatNodeType::LandscapeLayerBlend:
		{
			// The layer LIST is the material's declaration of its paint layers —
			// the Landscape tool paints exactly these, in this order (= weightmap
			// channel order). One name per row; adding/removing changes the pins.
			std::vector<std::string> names = HE::matLandscapeLayerNames(n.s);
			int removeAt = -1;
			for (size_t i = 0; i < names.size(); ++i)
			{
				ImGui::PushID(static_cast<int>(i));
				ImGui::SetNextItemWidth((kNodeW - 46.0f) * scale);
				if (ImGui::InputText("##ln", &names[i])) committed = false;
				if (ImGui::IsItemDeactivatedAfterEdit()) committed = true;
				ImGui::SameLine();
				if (EditorWidgets::dangerSmallButton("\xc3\x97")) { removeAt = static_cast<int>(i); committed = true; }
				ImGui::PopID();
			}
			if (removeAt >= 0 && names.size() > 1)
				names.erase(names.begin() + removeAt);
			if (static_cast<int>(names.size()) < HE::kMatMaxLandscapeLayers &&
			    EditorWidgets::smallButton("+ Layer"))
			{
				names.push_back("Layer " + std::to_string(names.size() + 1));
				committed = true;
			}
			if (static_cast<int>(names.size()) >= HE::kMatMaxLandscapeLayers)
				ImGui::TextDisabled("12 layers max (three RGBA weightmap pages)");
			// Rebuild `s`. The link surgery below happens ONLY for an explicit ×:
			// this runs every frame while the user types, and clearing a name
			// field to retype it (select-all, delete) makes
			// matLandscapeLayerNames drop that entry for a frame — dropping pins
			// on that would permanently cut the links of layers the user never
			// touched. A transiently shorter list is harmless on its own: the
			// links keep their pin index and reappear with the name.
			std::string joined;
			for (size_t i = 0; i < names.size(); ++i)
				joined += (i ? "\n" : "") + names[i];
			if (joined != n.s)
			{
				n.s = joined;
				// Removing layer k means layer k+1 BECOMES layer k, so the links
				// have to slide down with the names. Dropping only the tail pin
				// (what this used to do) left every layer after the removed one
				// wired to its predecessor's colour under the next name's label.
				if (g && removeAt >= 0)
				{
					g->disconnectInput(n.id, removeAt);
					for (auto& l : g->links)
						if (l.dstNode == n.id && l.dstPin > removeAt) --l.dstPin;
					for (int pin = static_cast<int>(names.size());
					     pin < HE::kMatMaxLandscapeLayers; ++pin)
						g->disconnectInput(n.id, pin);
				}
			}
			break;
		}
		case MatNodeType::UV:
			// Tiling = how often the texture repeats across the mesh's 0..1 UV
			// range; Offset shifts it. 1/0 is the raw mesh UV.
			ImGui::SetNextItemWidth((kNodeW - 62.0f) * scale);
			ImGui::DragFloat2("Tile", &n.p[0], 0.05f, 0.0f, 1024.0f);
			committed  = ImGui::IsItemDeactivatedAfterEdit();
			EditorWidgets::helpForLabel("Tile");
			ImGui::SetNextItemWidth((kNodeW - 62.0f) * scale);
			ImGui::DragFloat2("Off", &n.p[2], 0.01f);
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			EditorWidgets::helpForLabel("Off");
			break;
		case MatNodeType::ConstVec4:
			ImGui::SetNextItemWidth((kNodeW - 24.0f) * scale);
			ImGui::DragFloat4("##v4", n.p, 0.01f);
			committed = ImGui::IsItemDeactivatedAfterEdit();
			break;
		case MatNodeType::NormalMapSample:
		case MatNodeType::NormalMapArraySample:
		{
			ImGui::SetNextItemWidth((kNodeW - 76.0f) * scale);
			ImGui::DragFloat("Strength", &n.p[0], 0.05f, 0.0f, 4.0f);
			committed = ImGui::IsItemDeactivatedAfterEdit();
			EditorWidgets::helpForLabel("Strength");
			const std::string label = n.s.empty()
				? std::string("(mesh texture)")
				: std::filesystem::path(n.s).filename().string();
			ImGui::PushStyleColor(ImGuiCol_Text, HE::Ed::Theme::TextHeading);
			ImGui::TextWrapped("%s", label.c_str());
			ImGui::PopStyleColor();
			if (!n.s.empty() && EditorWidgets::dangerSmallButton("Clear")) { n.s.clear(); committed = true; }
			break;
		}
		case MatNodeType::TextureBombSample:
		case MatNodeType::NormalMapBombSample:
		case MatNodeType::TextureArrayBombSample:
		case MatNodeType::NormalMapArrayBombSample:
		{
			// The grid (Rot/Blend/Seed) sits in p[0..2] on all four, so the Albedo,
			// Normal and Mask reads of one layer agree when these three agree.
			const float w = (kNodeW - 76.0f) * scale;
			ImGui::SetNextItemWidth(w);
			ImGui::DragFloat("Rot", &n.p[0], 0.01f, 0.0f, 1.0f);
			committed = ImGui::IsItemDeactivatedAfterEdit();
			EditorWidgets::helpForLabel("Rot");
			ImGui::SetNextItemWidth(w);
			ImGui::DragFloat("Blend", &n.p[1], 0.1f, 1.0f, 32.0f);
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			EditorWidgets::helpForLabel("Blend");
			int seed = static_cast<int>(std::lround(n.p[2]));
			ImGui::SetNextItemWidth(w);
			if (ImGui::DragInt("Seed", &seed, 0.2f)) n.p[2] = static_cast<float>(seed);
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			EditorWidgets::helpForLabel("Seed");
			if (n.type == MatNodeType::NormalMapBombSample || n.type == MatNodeType::NormalMapArrayBombSample)
			{
				ImGui::SetNextItemWidth(w);
				ImGui::DragFloat("Strength", &n.p[3], 0.05f, 0.0f, 4.0f);
				committed |= ImGui::IsItemDeactivatedAfterEdit();
				EditorWidgets::helpForLabel("Strength");
			}
			const std::string label = n.s.empty()
				? std::string("(mesh texture)")
				: std::filesystem::path(n.s).filename().string();
			ImGui::PushStyleColor(ImGuiCol_Text, HE::Ed::Theme::TextHeading);
			ImGui::TextWrapped("%s", label.c_str());
			ImGui::PopStyleColor();
			if (!n.s.empty() && EditorWidgets::dangerSmallButton("Clear")) { n.s.clear(); committed = true; }
			break;
		}
		case MatNodeType::TextureSample:
		case MatNodeType::TextureArraySample:
		{
			// A picked texture shows its filename + a clear button; the drop target
			// itself is the whole node body (handled in the node loop). Empty = the
			// material's own base/mesh texture.
			const std::string label = n.s.empty()
				? std::string("(mesh texture)")
				: std::filesystem::path(n.s).filename().string();
			ImGui::PushStyleColor(ImGuiCol_Text, HE::Ed::Theme::TextHeading);
			ImGui::TextWrapped("%s", label.c_str());
			ImGui::PopStyleColor();
			if (!n.s.empty() && EditorWidgets::dangerSmallButton("Clear")) { n.s.clear(); committed = true; }
			ImGui::TextDisabled("(drop, or right-click » Set Texture)");
			break;
		}
		case MatNodeType::Output:
		{
			// The Lit toggle and the domain live ON the node; the blend mode
			// (which re-shapes the node's pins) is a MATERIAL-level setting
			// edited in the tab header.
			const bool ui = n.p[3] > 0.5f;
			bool lit = n.p[0] > 0.5f;
			ImGui::BeginDisabled(ui);   // a UI material has nothing to light it
			if (EditorWidgets::checkbox("Lit", &lit)) { n.p[0] = lit ? 1.0f : 0.0f; committed = true; }
			ImGui::EndDisabled();
			ImGui::SetNextItemWidth((kNodeW - 24.0f) * scale);
			int dom = ui ? 1 : 0;
			static const char* kDomains[] = { "Surface", "User Interface" };
			if (ImGui::Combo("##domain", &dom, kDomains, 2))
			{
				n.p[3] = static_cast<float>(dom);
				committed = true;
			}
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip(
					"Where this material may be used.\n\n"
					"Surface: on geometry in the world. The full PBR set, lit by\n"
					"the scene and fogged with it.\n\n"
					"User Interface: on a widget. Drawn in screen space after the\n"
					"scene, so there is no light, no fog and no world position —\n"
					"the graph's colour IS the pixel. Only a UI material can be\n"
					"put on a widget, and only a Surface one on a mesh.");
			if (ui)
				ImGui::TextDisabled("Unlit: no scene lighting here.");
			break;
		}
		case MatNodeType::ParamFloat:
			if (drawName) {
				ImGui::SetNextItemWidth((kNodeW - 24.0f) * scale);
				paramNameField(n.s);
				committed |= ImGui::IsItemDeactivatedAfterEdit();
			}
			ImGui::SetNextItemWidth((kNodeW - 24.0f) * scale);
			// Metadata slider range (p[1]/p[2]): min < max → bounded slider, else free drag.
			if (n.p[1] < n.p[2])
				ImGui::SliderFloat("##v", &n.p[0], n.p[1], n.p[2]);
			else
				ImGui::DragFloat("##v", &n.p[0], 0.01f);
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			break;
		case MatNodeType::ParamColor:
			if (drawName) {
				ImGui::SetNextItemWidth((kNodeW - 24.0f) * scale);
				paramNameField(n.s);
				committed |= ImGui::IsItemDeactivatedAfterEdit();
			}
			ImGui::SetNextItemWidth((kNodeW - 24.0f) * scale);
			ImGui::ColorEdit3("##c", n.p, ImGuiColorEditFlags_Float);
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			break;
		case MatNodeType::FnInput:
		case MatNodeType::FnOutput:
		{
			if (drawName) {
				ImGui::SetNextItemWidth((kNodeW - 24.0f) * scale);
				paramNameField(n.s);
				committed |= ImGui::IsItemDeactivatedAfterEdit();
			}
			static const char* kTypes[] = { "Float", "Vec2", "Vec3", "Vec4" };
			int t = std::clamp(static_cast<int>(n.p[0]), 0, 3);
			ImGui::SetNextItemWidth((kNodeW - 24.0f) * scale);
			if (ImGui::Combo("##type", &t, kTypes, 4)) { n.p[0] = (float)t; committed = true; }
			break;
		}
		// ── v5: baked constant bool + new parameter types ──
		case MatNodeType::ConstBool:
		{
			bool on = n.p[0] > 0.5f;
			if (EditorWidgets::checkbox("True", &on)) { n.p[0] = on ? 1.0f : 0.0f; committed = true; }
			break;
		}
		case MatNodeType::ParamVec2:
			if (drawName) {
				ImGui::SetNextItemWidth((kNodeW - 24.0f) * scale);
				paramNameField(n.s);
				committed |= ImGui::IsItemDeactivatedAfterEdit();
			}
			ImGui::SetNextItemWidth((kNodeW - 24.0f) * scale);
			ImGui::DragFloat2("##v2", n.p, 0.01f);
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			break;
		case MatNodeType::ParamVec4:
			if (drawName) {
				ImGui::SetNextItemWidth((kNodeW - 24.0f) * scale);
				paramNameField(n.s);
				committed |= ImGui::IsItemDeactivatedAfterEdit();
			}
			ImGui::SetNextItemWidth((kNodeW - 24.0f) * scale);
			ImGui::DragFloat4("##v4", n.p, 0.01f);
			committed |= ImGui::IsItemDeactivatedAfterEdit();
			break;
		case MatNodeType::ParamBool:
		{
			if (drawName) {
				ImGui::SetNextItemWidth((kNodeW - 24.0f) * scale);
				paramNameField(n.s);
				committed |= ImGui::IsItemDeactivatedAfterEdit();
			}
			bool on = n.p[0] > 0.5f;
			if (EditorWidgets::checkbox("Default", &on)) { n.p[0] = on ? 1.0f : 0.0f; committed = true; }
			break;
		}
		// ── v8: compile-time switch — toggling REGENERATES the shader (that's the point) ──
		case MatNodeType::StaticSwitch:
		{
			bool on = n.p[0] > 0.5f;
			if (EditorWidgets::checkbox("On (default)", &on)) { n.p[0] = on ? 1.0f : 0.0f; committed = true; }
			break;
		}
		// ── v15: bombing cells — the seed picks the set of numbers; Cell and Blend are pins ──
		case MatNodeType::BombCells:
		{
			int seed = static_cast<int>(std::lround(n.p[0]));
			ImGui::SetNextItemWidth((kNodeW - 76.0f) * scale);
			if (ImGui::DragInt("Seed", &seed, 0.2f)) n.p[0] = static_cast<float>(seed);
			committed = ImGui::IsItemDeactivatedAfterEdit();
			EditorWidgets::helpForLabel("Seed");
			break;
		}
		// ── v6: procedural texture — inline Scale (bigger = finer speckle) ──
		case MatNodeType::NoiseTexture:
			ImGui::SetNextItemWidth((kNodeW - 60.0f) * scale);
			ImGui::DragFloat("Scale", &n.p[0], 0.1f, 0.01f, 256.0f);
			committed = ImGui::IsItemDeactivatedAfterEdit();
			EditorWidgets::helpForLabel("Scale");
			break;
		default: break;
	}
	return committed;
}

// Nodes whose `s` is a picked texture path: the filename row, the Content-Browser
// drop target and the "Set Texture" menu belong to all eight.
bool isTextureNode(MatNodeType t)
{
	return HE::matNodeSamplesTexture(t);
}

// Vertical space (graph units) the node reserves for its inline VALUE widgets. The
// editable NAME row (for named nodes) is drawn in the body too now (the header carries
// the node TYPE name via Model.title), so it is added on top of the value height.
float nodeValueHeight(const MatGraphNode& n)
{
	const MatNodeType type = n.type;
	const HE::MatNodeDesc& d = HE::matNodeDesc(type);
	if (type == MatNodeType::LandscapeFoliage) return 30.0f;      // the asset slot
	if (type == MatNodeType::Output) return 52.0f;                // Lit toggle + domain combo
	if (d.paramCount == 0 && !isTextureNode(type)) return 0.0f;
	if (HE::matNodeIsBombing(type))                                // Rot/Blend/Seed (+Strength) + filename
		return 44.0f + 26.0f * static_cast<float>(d.paramCount);
	if (isTextureNode(type)) return 44.0f;                         // filename + hint rows
	if (type == MatNodeType::ConstVec4 || type == MatNodeType::ParamVec4) return 30.0f; // vec4 drag row
	if (type == MatNodeType::UV) return 52.0f;                    // tiling + offset rows
	if (type == MatNodeType::LandscapeLayerBlend)                 // one row per layer + "+ Layer"
		return 26.0f * static_cast<float>(HE::matLandscapeLayerNames(n.s).size()) + 26.0f;
	return 26.0f;                                                 // one value/combo row
}

bool isParamNode(MatNodeType t)
{
	return t == MatNodeType::ParamFloat || t == MatNodeType::ParamColor ||
	       t == MatNodeType::ParamVec2  || t == MatNodeType::ParamVec4  ||
	       t == MatNodeType::ParamBool;
}
bool isConstNode(MatNodeType t)
{
	return t == MatNodeType::ConstFloat || t == MatNodeType::ConstColor ||
	       t == MatNodeType::ConstVec2  || t == MatNodeType::ConstVec4  ||
	       t == MatNodeType::ConstBool;
}
// Nodes that carry an editable NAME/label drawn in the node BODY (params + constants +
// function-interface pins). The name (n.s) drives the uniform name for params and the
// interface name for FnInput/FnOutput; for constants it is a cosmetic label for
// readability (does not affect codegen). The colored header shows the node TYPE name.
bool isNamedNode(MatNodeType t)
{
	return isParamNode(t) || isConstNode(t) ||
	       t == MatNodeType::FnInput || t == MatNodeType::FnOutput ||
	       t == MatNodeType::StaticSwitch;
}

// Total body height (graph units) the shared canvas reserves under the pins: the editable
// name row (named nodes) plus the inline VALUE widgets. GraphEditor scales it by the zoom.
float matNodeBodyHeight(const MatGraphNode& n)
{
	float h = nodeValueHeight(n);
	if (isNamedNode(n.type)) h += 26.0f; // name InputText row
	return h;
}

// Central "Parameters & Constants" panel: every Param/Const node of the graph in
// one list with its typed widget, so values can be set centrally instead of hunting
// nodes on the canvas. Reuses the inline node widgets (rename + value for params,
// value for constants). Returns true if any value was committed (→ regenerate).
bool drawParamConstPanel(MaterialGraph& graph)
{
	std::vector<MatGraphNode*> params, consts;
	for (auto& n : graph.nodes)
	{
		if (isParamNode(n.type))  params.push_back(&n);
		else if (isConstNode(n.type)) consts.push_back(&n);
	}
	if (params.empty() && consts.empty()) return false;

	bool committed = false;
	if (!params.empty())
	{
		// The parameter list and the "…" popup behind each row. Its own scope: a
		// parameter's Min is not a node's value, it is what the slider that edits
		// that value is allowed to reach.
		HE::Ed::Help::Scope helpScope("Material Parameter");

		ImGui::TextDisabled("Parameters (runtime-settable uniforms)");
		ImGui::Separator();
		// Group by the params' metadata group (first-seen order; "" first as ungrouped).
		std::vector<std::string> groupOrder;
		auto groupOf = [](const MatGraphNode* n){ return n->group; };
		std::set<std::string> seenGroups;
		for (MatGraphNode* n : params)
			if (seenGroups.insert(groupOf(n)).second)
				groupOrder.push_back(groupOf(n));
		std::stable_sort(groupOrder.begin(), groupOrder.end(),
			[](const std::string& a, const std::string& b){ return a.empty() && !b.empty(); });
		for (const std::string& grp : groupOrder)
		{
			if (!grp.empty()) { ImGui::Spacing(); ImGui::SeparatorText(grp.c_str()); }
			for (MatGraphNode* n : params)
			{
				if (groupOf(n) != grp) continue;
				ImGui::PushID(n->id);
				committed |= nodeParamWidgets(*n, 1.0f, true, &graph);
				// Tooltip marker + metadata editor ("⋯" popup: slider range/group/tooltip).
				ImGui::SameLine();
				// The hand-written tooltip this used to carry is now the help
				// entry — two tooltips for one button, one drawn inline and one at
				// the end of the frame, is what having both would mean.
				if (paramGlyph("##pmetabtn", false)) ImGui::OpenPopup("##pmeta");
				EditorWidgets::helpForLabel("..");
				if (!n->tooltip.empty())
				{
					ImGui::SameLine(0.0f, 0.0f);
					paramGlyph("##ptip", true);
					// The author of the material wrote this hint, so it is a sentence
					// of unknown length, and a tooltip window sizes itself to its
					// widest line. SetTooltip on such a string produces a strip of
					// text stretched across the whole screen — legible in the sense
					// that nothing is cut off, and cheap-looking in exactly the way a
					// horizontal scrollbar is. Wrapping at a fixed column instead
					// gives it the shape of a paragraph. The column has to be an
					// absolute x: a tooltip auto-fits its width to its contents, so
					// wrapping "at the window's right edge" would be asking the text
					// to wrap at a position the text itself decides.
					// The inner scope is not decoration: the guard pops the wrap
					// position in its destructor, and that has to happen while the
					// tooltip window is still the current one. Let it run after
					// EndTooltip and it pops the panel's stack instead of the
					// tooltip's — one window loses a wrap it never pushed, another
					// underflows. Every guard below is placed with the same rule.
					// BeginTooltip is asked as a question — here and at every other
					// hand-written tooltip in the editor — because imgui.h says
					// EndTooltip is only to be called when BeginTooltip returned true.
					// The vendored BeginTooltipEx ends in a hard `return true` today,
					// so a bare call happens to work; that is what lets the unguarded
					// shape survive review until the day the return value means
					// something and every one of them ends a window it never began.
					if (ImGui::IsItemHovered())
					{
						if (ImGui::BeginTooltip())
						{
							{
								EditorWidgets::WrapText wrap(ImGui::GetFontSize() * 35.0f);
								ImGui::TextUnformatted(n->tooltip.c_str());
							}
							ImGui::EndTooltip();
						}
					}
				}
				if (ImGui::BeginPopup("##pmeta"))
				{
					ImGui::TextDisabled("Parameter metadata");
					if (n->type == MatNodeType::ParamFloat)
					{
						ImGui::SetNextItemWidth(64.0f);
						ImGui::DragFloat("Min", &n->p[1], 0.05f);
						committed |= ImGui::IsItemDeactivatedAfterEdit();
						EditorWidgets::helpForLabel("Min");
						ImGui::SameLine();
						ImGui::SetNextItemWidth(64.0f);
						ImGui::DragFloat("Max", &n->p[2], 0.05f);
						committed |= ImGui::IsItemDeactivatedAfterEdit();
						EditorWidgets::helpForLabel("Max");
						ImGui::TextDisabled("(min < max shows a slider)");
					}
					ImGui::SetNextItemWidth(150.0f);
					ImGui::InputText("Group", &n->group);
					committed |= ImGui::IsItemDeactivatedAfterEdit();
					EditorWidgets::helpForLabel("Group");
					ImGui::SetNextItemWidth(150.0f);
					ImGui::InputText("Tooltip", &n->tooltip);
					committed |= ImGui::IsItemDeactivatedAfterEdit();
					EditorWidgets::helpForLabel("Tooltip");
					ImGui::EndPopup();
				}
				ImGui::PopID();
			}
		}
	}
	if (!consts.empty())
	{
		if (!params.empty()) ImGui::Spacing();
		ImGui::TextDisabled("Constants (baked into the shader)");
		ImGui::Separator();
		// The node's own name, else its type numbered: two rows that both read
		// "Color" did not say which node each one edits.
		std::unordered_map<int, int> seen;
		for (MatGraphNode* n : consts)
		{
			ImGui::PushID(n->id);
			const int nth = ++seen[static_cast<int>(n->type)];
			const std::string label = !n->s.empty() ? n->s
				: std::string(HE::matNodeDesc(n->type).name) + " " + std::to_string(nth);
			ImGui::TextUnformatted(label.c_str());
			ImGui::SameLine(90.0f);
			committed |= nodeParamWidgets(*n, 1.0f, true, &graph);
			ImGui::PopID();
		}
	}
	return committed;
}

// ── Displacement pin (Thema 207) ──────────────────────────────────────────────
// The link into the Output node's Displacement pin, or null when it is not wired.
const HE::MatGraphLink* displacementLink(const MaterialGraph& g, int outId)
{
	for (const HE::MatGraphLink& l : g.links)
		if (l.dstNode == outId && l.dstPin == HE::kMatOutputDisplacementPin) return &l;
	return nullptr;
}

// The type the registry gives the pin that feeds Displacement. Reroutes are
// followed to what feeds them; a FunctionCall's outputs are not known here and
// count as Float, so they never warn. The pin is a Float: anything wider is cut
// to its first component (x, or red of a texture), which the codegen does
// silently, so the editor is the one place that can say it.
MatPinType displacementSourceType(const MaterialGraph& g, int outId)
{
	const HE::MatGraphLink* l = displacementLink(g, outId);
	for (int hop = 0; l && hop < 64; ++hop)
	{
		const MatGraphNode* src = g.findNode(l->srcNode);
		if (!src || src->type == MatNodeType::FunctionCall) break;
		if (src->type != MatNodeType::Reroute)
		{
			const auto& outs = HE::matNodeDesc(src->type).outputs;
			return l->srcPin >= 0 && l->srcPin < (int)outs.size() ? outs[l->srcPin].type
			                                                      : MatPinType::Float;
		}
		const HE::MatGraphLink* in = nullptr;
		for (const HE::MatGraphLink& r : g.links)
			if (r.dstNode == src->id) { in = &r; break; }
		l = in;
	}
	return MatPinType::Float;
}

const char* backendLabel(HE::RendererBackend b)
{
	switch (b)
	{
		case HE::RendererBackend::OpenGL:   return "OpenGL";
		case HE::RendererBackend::D3D11:    return "D3D11";
		case HE::RendererBackend::D3D12:    return "D3D12";
		case HE::RendererBackend::Vulkan:   return "Vulkan";
		case HE::RendererBackend::Metal:    return "Metal";
		case HE::RendererBackend::Software: return "Software";
		default:                            return "this renderer";
	}
}

// ── Pin list for the shared canvas ────────────────────────────────────────────
// Build the GraphEditor::Pin list for one material node, reusing the same pin-index
// semantics the graph links use: input pin `id` = the registry pin index (identity
// except the Output node, whose blend mode hides/renames pin 4 — matOutputPins gives
// the row→registry map); output pin `id` = the sequential output index. FunctionCall
// pins come from the referenced function graph's interface.
std::vector<GraphEditor::Pin> matNodePins(AppContext& ctx, const MatGraphNode& n)
{
	const MatNodeDesc& d = HE::matNodeDesc(n.type);
	std::vector<HE::MatPinDesc> dynIn, dynOut;
	const std::vector<HE::MatPinDesc>* nodeIns  = &d.inputs;
	const std::vector<HE::MatPinDesc>* nodeOuts = &d.outputs;
	std::vector<int> inPinIndex; // row → registry pin index (Output only differs)
	if (n.type == MatNodeType::Output)
	{
		HE::matOutputPins(std::clamp(static_cast<int>(n.p[1]), 0, 2), dynIn, inPinIndex);
		nodeIns = &dynIn;
	}
	if (n.type == MatNodeType::FunctionCall)
		if (const HE::MaterialGraph* fn = loadFunctionGraph(ctx, n.s))
		{
			HE::matFunctionPins(*fn, dynIn, dynOut);
			nodeIns = &dynIn; nodeOuts = &dynOut;
		}
	// Landscape Layer Blend: one input pin per layer name, in weightmap-channel
	// order — the node's own list is the material's layer declaration.
	std::vector<std::string> layerNames;
	if (n.type == MatNodeType::LandscapeLayerBlend)
	{
		layerNames = HE::matLandscapeLayerNames(n.s);
		for (const std::string& nm : layerNames)
			dynIn.push_back({ nm.c_str(), MatPinType::Vec3, 0.0f });
		nodeIns = &dynIn;
	}

	std::vector<GraphEditor::Pin> pins;
	pins.reserve(nodeIns->size() + nodeOuts->size());
	for (int i = 0; i < (int)nodeIns->size(); ++i)
	{
		const int pinIdx = i < (int)inPinIndex.size() ? inPinIndex[i] : i;
		pins.push_back({ pinIdx, (*nodeIns)[i].name, pinColor((*nodeIns)[i].type), true,  false });
	}
	for (int i = 0; i < (int)nodeOuts->size(); ++i)
		pins.push_back({ i, (*nodeOuts)[i].name, pinColor((*nodeOuts)[i].type), false, false });
	return pins;
}

// The header title shown by the shared canvas: the node TYPE name (FunctionCall shows
// the referenced function's file stem). The editable instance NAME lives in the body.
std::string matNodeTitle(const MatGraphNode& n)
{
	if (n.type == MatNodeType::FunctionCall)
	{
		std::string t = std::filesystem::path(n.s).stem().string();
		return t.empty() ? std::string("Material Function") : t;
	}
	return HE::matNodeDesc(n.type).name;
}

// ── The material node canvas, on the shared GraphEditor component ──────────────
// Mirrors UIEditorPanel::drawGraphCanvas: builds a Model adapter over st.graph, syncs
// the host selection into geState, and maps every material-specific feature (comments,
// on-node params, per-node preview, context menu, function open, clipboard) through the
// component's hooks. Sets the caller's edit flags so the shared post-canvas block can
// regenerate + snapshot.
void drawMaterialCanvas(State& st, AppContext& ctx, bool assetOk,
                        const ImVec2& avail, bool& structuralEdit, bool& paramEdit,
                        bool& commentEdit, int& deleteNode)
{
	// Per-node preview toggle picked from the context menu (0 = none this frame).
	int togglePreviewNode = 0;

	GraphEditor::Model m;
	m.multiSelect = true;
	m.nodeIds = [&st]{ std::vector<int> ids; ids.reserve(st.graph.nodes.size());
		for (const auto& n : st.graph.nodes) ids.push_back(n.id); return ids; };
	m.getPos = [&st](int id, float& x, float& y){ if (const MatGraphNode* n = st.graph.findNode(id)) { x = n->x; y = n->y; } };
	m.setPos = [&st](int id, float x, float y){ if (MatGraphNode* n = st.graph.findNode(id)) { n->x = x; n->y = y; } };
	m.title  = [&st](int id){ const MatGraphNode* n = st.graph.findNode(id); return n ? matNodeTitle(*n) : std::string(); };
	m.headerColor = [&st](int id){ const MatGraphNode* n = st.graph.findNode(id);
		return categoryColor(n ? HE::matNodeDesc(n->type).category : ""); };
	m.pins = [&st, &ctx](int id){ const MatGraphNode* n = st.graph.findNode(id);
		return n ? matNodePins(ctx, *n) : std::vector<GraphEditor::Pin>{}; };
	m.links = [&st]{ std::vector<std::array<int,4>> ls; ls.reserve(st.graph.links.size());
		for (const auto& l : st.graph.links) ls.push_back({ l.srcNode, l.srcPin, l.dstNode, l.dstPin }); return ls; };
	m.connect = [&st](int oN, int oP, int iN, int iP){ return st.graph.connect(oN, oP, iN, iP); };
	// Alt+click a pin severs its link(s): an input drops its single incoming link; an
	// output drops every link leaving it.
	m.clearPinLinks = [&st](int node, int pin, bool input)
	{
		if (input) st.graph.disconnectInput(node, pin);
		else st.graph.links.erase(std::remove_if(st.graph.links.begin(), st.graph.links.end(),
			[&](const HE::MatGraphLink& l){ return l.srcNode == node && l.srcPin == pin; }),
			st.graph.links.end());
	};
	// Delete removes any node except the material Output (which is a singleton).
	m.removeNode = [&st](int id){ if (const MatGraphNode* n = st.graph.findNode(id); n && n->type != MatNodeType::Output) st.graph.removeNode(id); };

	// ── On-node body: editable name (named nodes) + inline value widgets ──────────
	m.nodeBodyHeight = [&st](int id){ const MatGraphNode* n = st.graph.findNode(id); return n ? matNodeBodyHeight(*n) : 0.0f; };
	m.drawNodeBody = [&st, &paramEdit, &structuralEdit, &ctx](int id, ImVec2 bodyMin, ImVec2 bodyMax, float zoom)
	{
		MatGraphNode* n = st.graph.findNode(id);
		if (!n) return;
		// Texture Sample / Normal Map: the whole body is a Content-Browser drop target.
		// Submit it FIRST (behind, AllowOverlap) so the label + Clear button drawn on top
		// still take their clicks.
		if (isTextureNode(n->type))
		{
			ImGui::SetCursorScreenPos(bodyMin);
			ImGui::SetNextItemAllowOverlap();
			ImGui::InvisibleButton("##texdrop", ImVec2(std::max((bodyMax.x - bodyMin.x), 1.0f),
			                                           std::max((bodyMax.y - bodyMin.y), 1.0f)));
			// Path-valued slot: the node stores a content-relative texture path, not a
			// UUID, so only the drop RESOLUTION is shared — assetDropSlot draws a UUID
			// slot and does not fit. One deliberate behaviour change: a file outside the
			// content/engine roots is now rejected (with the shared "not a texture"
			// warning) instead of being stored as an ABSOLUTE path, which the generated
			// shader could never resolve on another machine anyway.
			if (const EditorWidgets::AssetDrop drop =
					EditorWidgets::acceptAssetDrop(ctx, HE::AssetType::Texture, "texture"))
			{
				n->s = drop.relPath;
				structuralEdit = true; // texture list changed → regenerate
			}
		}
		// Landscape Foliage: a metadata node with no pins, so its one control is the
		// slot for the LandscapeFoliageLayer it names. Click it for a picker over
		// every foliage set in the project, or drop one from the Content Browser. The
		// node keeps the asset's UUID in `s` (matFoliageSetIdToString), so a rename or
		// move of the file never breaks the link. The shader text does not change when
		// the set does; the structural edit only re-reads the material's metadata.
		if (n->type == MatNodeType::LandscapeFoliage)
		{
			ImGui::SetCursorScreenPos(bodyMin);
			pushWidgetScale(zoom);
			HE::UUID setId = HE::matFoliageSetIdFromString(n->s);
			// A set saved with the material is not necessarily resident (it may still be
			// on the EngineContent server): ask for it once so the slot can show its name.
			if (setId != HE::UUID{} && ctx.contentManager && !ctx.contentManager->getLandscapeFoliageLayer(setId))
			{
				static std::unordered_set<HE::UUID> s_asked;
				if (s_asked.insert(setId).second) ctx.contentManager->loadAssetAsync(setId);
			}
			const std::string slotId = "foliageset" + std::to_string(n->id);
			if (EditorWidgets::assetDropSlot(ctx, nullptr, setId, HE::AssetType::LandscapeFoliageLayer,
			                                 slotId.c_str(), "(pick a foliage set)", "landscape foliage layer",
			                                 /*showClear=*/true, /*undo=*/false, "Material Node/Foliage Set")
			    != EditorWidgets::SlotAction::None)
			{
				n->s = HE::matFoliageSetIdToString(setId);
				structuralEdit = true; // regenerate → MaterialAsset::foliageSetId
			}
			popWidgetScale();
			return;
		}
		// Align the name field with the value widgets below it: both sit at the
		// child window's content-left (= bodyMin.x). Flowed widgets reset to that
		// X on each line break, so the name must use the same X (not an extra
		// offset) or it ends up indented while the values sit flush-left.
		ImGui::SetCursorScreenPos(ImVec2(bodyMin.x, bodyMin.y));
		pushWidgetScale(zoom);
		// Editable instance NAME (params/consts/fn-interface). The header carries the type.
		if (isNamedNode(n->type))
		{
			ImGui::SetNextItemWidth((kNodeW - 20.0f) * zoom);
			const char* hint = isConstNode(n->type) ? HE::matNodeDesc(n->type).name : "name";
			ImGui::InputTextWithHint("##hdrname", hint, &n->s);
			if (ImGui::IsItemDeactivatedAfterEdit()) paramEdit = true; // rename → regenerate
		}
		// Inline VALUE widgets (name drawn above, so drawName=false).
		if (HE::matNodeDesc(n->type).paramCount > 0 || n->type == MatNodeType::TextureSample ||
		    n->type == MatNodeType::TextureArraySample)
			if (nodeParamWidgets(*n, zoom, /*drawName=*/false, &st.graph)) paramEdit = true;
		popWidgetScale();
	};

	// ── Comments: boxes drawn behind the nodes, dragged/resized/renamed in front. ──
	m.drawBehind = [&st](ImDrawList* dl, ImVec2 origin, ImVec2 pan, float zoom)
	{
		ImFont* const font = ImGui::GetFont();
		const float fsz = ImGui::GetFontSize() * zoom;
		for (const auto& cb : st.graph.comments)
		{
			const ImVec2 cp(origin.x + pan.x + cb.x * zoom, origin.y + pan.y + cb.y * zoom);
			const ImVec2 cs(cb.w * zoom, cb.h * zoom);
			const float  headH = 24.0f * zoom;
			dl->AddRectFilled(cp, ImVec2(cp.x + cs.x, cp.y + cs.y), IM_COL32(255, 210, 110, 16), 6.0f);
			dl->AddRectFilled(cp, ImVec2(cp.x + cs.x, cp.y + headH), IM_COL32(255, 210, 110, 48), 6.0f,
			                  ImDrawFlags_RoundCornersTop);
			dl->AddRect(cp, ImVec2(cp.x + cs.x, cp.y + cs.y), IM_COL32(255, 210, 110, 130), 6.0f);
			if (st.editingComment == cb.id) continue; // title drawn by the InputText below
			const char* title = cb.text.empty() ? "(double-click to name)" : cb.text.c_str();
			dl->AddText(font, fsz, ImVec2(cp.x + 6.0f * zoom, cp.y + 4.0f * zoom),
			            cb.text.empty() ? IM_COL32(230, 210, 160, 130) : IM_COL32(240, 225, 190, 255), title);
		}
	};

	// Comment interaction runs BEFORE node interaction so grabbing a comment header (or
	// its resize grip) does not also drag a node underneath. Returns true when a comment
	// is being grabbed → the component skips its own node/selection/pan handling.
	m.interactBehind = [&st, &commentEdit](ImVec2 origin, ImVec2 pan, float zoom, bool hovered) -> bool
	{
		bool grabbed = false;
		int  deleteComment = 0;
		for (auto& cb : st.graph.comments)
		{
			const ImVec2 cp(origin.x + pan.x + cb.x * zoom, origin.y + pan.y + cb.y * zoom);
			const ImVec2 cs(cb.w * zoom, cb.h * zoom);
			const float  headH = 24.0f * zoom;
			ImGui::PushID(cb.id);
			const bool editingTitle = st.editingComment == cb.id;
			if (!editingTitle)
			{
				// Header: a drag handle that moves the box AND every node whose center lies
				// inside it (group semantics); double-click swaps in an InputText.
				ImGui::SetCursorScreenPos(cp);
				ImGui::InvisibleButton("##cmove", ImVec2(std::max(cs.x, 1.0f), headH),
				                       ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
				// Hovering the header hands ALL its interaction to the comment (move on
				// left-drag, context menu on right-click, rename on double-click) and keeps
				// the shared canvas from also box-selecting / opening the add-node popup here.
				if (ImGui::IsItemHovered()) grabbed = true;
				if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
					st.editingComment = cb.id;
				else if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
				{
					const float dxg = ImGui::GetIO().MouseDelta.x / zoom;
					const float dyg = ImGui::GetIO().MouseDelta.y / zoom;
					for (auto& nn : st.graph.nodes)
					{
						const float cxn = nn.x + kNodeW * 0.5f, cyn = nn.y + 40.0f; // ≈ node center
						if (cxn >= cb.x && cxn <= cb.x + cb.w && cyn >= cb.y && cyn <= cb.y + cb.h)
						{ nn.x += dxg; nn.y += dyg; }
					}
					cb.x += dxg; cb.y += dyg;
				}
				if (ImGui::IsItemActive() || ImGui::IsItemActivated()) grabbed = true;
				if (ImGui::IsItemDeactivated()) commentEdit = true; // move finished → persist
				if (ImGui::BeginPopupContextItem("##cmtCtx"))
				{
					HE::Ed::Help::Scope helpScope("Material Graph");
					if (ImGui::MenuItem("Rename")) st.editingComment = cb.id;
					if (EditorWidgets::dangerMenuItem("Delete Comment")) deleteComment = cb.id;
					ImGui::EndPopup();
				}
			}
			else
			{
				ImGui::SetCursorScreenPos(ImVec2(cp.x + 6.0f * zoom, cp.y + 2.0f * zoom));
				ImGui::SetNextItemWidth(std::max(cs.x - 12.0f * zoom, 40.0f));
				ImGui::PushStyleColor(ImGuiCol_FrameBg,        ImVec4(0, 0, 0, 0.25f));
				ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0.30f));
				ImGui::PushStyleColor(ImGuiCol_FrameBgActive,  ImVec4(0, 0, 0, 0.35f));
				pushWidgetScale(zoom);
				if (ImGui::IsWindowAppearing() || !ImGui::IsAnyItemActive())
					ImGui::SetKeyboardFocusHere();
				ImGui::InputTextWithHint("##ctitle", "comment", &cb.text);
				if (ImGui::IsItemDeactivated()) { st.editingComment = 0; commentEdit = true; }
				popWidgetScale();
				ImGui::PopStyleColor(3);
				grabbed = true; // editing the title consumes the mouse
			}
			// Resize grip (bottom-right corner).
			const float grip = 14.0f * zoom;
			ImGui::SetCursorScreenPos(ImVec2(cp.x + cs.x - grip, cp.y + cs.y - grip));
			ImGui::InvisibleButton("##cresize", ImVec2(grip, grip));
			if (ImGui::IsItemHovered() || ImGui::IsItemActive())
				ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNWSE);
			if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left))
			{
				cb.w = std::max(80.0f, cb.w + ImGui::GetIO().MouseDelta.x / zoom);
				cb.h = std::max(60.0f, cb.h + ImGui::GetIO().MouseDelta.y / zoom);
			}
			if (ImGui::IsItemHovered() || ImGui::IsItemActive()) grabbed = true;
			if (ImGui::IsItemDeactivated()) commentEdit = true; // resize finished → persist
			// Grip decoration.
			ImDrawList* dl = ImGui::GetWindowDrawList();
			dl->AddTriangleFilled(ImVec2(cp.x + cs.x - 2, cp.y + cs.y - grip + 2),
			                      ImVec2(cp.x + cs.x - 2, cp.y + cs.y - 2),
			                      ImVec2(cp.x + cs.x - grip + 2, cp.y + cs.y - 2),
			                      IM_COL32(255, 210, 110, 150));
			ImGui::PopID();
		}
		if (deleteComment != 0)
		{
			st.graph.comments.erase(std::remove_if(st.graph.comments.begin(), st.graph.comments.end(),
				[&](const HE::MatGraphComment& c){ return c.id == deleteComment; }),
				st.graph.comments.end());
			commentEdit = true;
		}
		(void)hovered;
		return grabbed;
	};

	// ── Per-node preview highlight: cyan halo + dot on the previewed node. ──
	// `m` is drawn below in this same function, so the reference outlives the call.
	m.drawFront = [&st, &m](ImDrawList* dl, ImVec2 origin, ImVec2 pan, float zoom)
	{
		if (st.previewNodeId == 0) return;
		const MatGraphNode* n = st.graph.findNode(st.previewNodeId);
		if (!n) return;
		// The canvas' own box: nodes are as wide as their content now.
		const ImVec2 gs = GraphEditor::nodeLayout(m, st.previewNodeId).size;
		const ImVec2 p(origin.x + pan.x + n->x * zoom, origin.y + pan.y + n->y * zoom);
		const float h = gs.y * zoom;
		const float w = gs.x * zoom;
		dl->AddRect(p, ImVec2(p.x + w, p.y + h), IM_COL32(80, 200, 255, 220), 5.0f, 0, 2.0f);
		dl->AddCircleFilled(ImVec2(p.x + w - 2.0f * zoom, p.y - 2.0f * zoom), 5.0f * zoom, IM_COL32(80, 200, 255, 255));
	};

	// ── Per-node context menu (Open Function / Preview This Node / Delete). ──
	m.drawNodeContextMenu = [&st, &deleteNode, &togglePreviewNode, &structuralEdit, &ctx](int nodeId)
	{
		HE::Ed::Help::Scope helpScope("Material Node");

		const MatGraphNode* n = st.graph.findNode(nodeId);
		if (!n) return;
		const bool deletable = n->type != MatNodeType::Output;
		// Pick a texture from a dropdown (no path typing; drag-drop still works).
		if (isTextureNode(n->type))
		{
			// A submenu header cannot be asked about after its body has begun —
			// by then the last item is inside the popup, not the header. So the
			// lookup happens while the header is still the last thing submitted,
			// and only while the submenu is shut: once it is open it is answering
			// the question itself.
			const bool openTex = ImGui::BeginMenu("Set Texture");
			if (!openTex) EditorWidgets::helpForLabel("Set Texture");
			if (openTex)
			{
				if (EditorWidgets::menuItem("(mesh texture)", nullptr, n->s.empty()))
					if (MatGraphNode* mn = st.graph.findNode(nodeId)) { mn->s.clear(); structuralEdit = true; }
				// Taken as the submenu opens, like the preview-subject picker
				// below, not once per frame it stays open (EDT-1101).
				static std::vector<HcEditorUtil::ClassRef> s_textures;
				if (ImGui::IsWindowAppearing())
					s_textures = HcEditorUtil::listAssets(ctx.contentManager, HE::AssetType::Texture);
				for (const auto& a : s_textures)
					if (ImGui::MenuItem((a.label + "##" + a.path).c_str(), nullptr, n->s == a.path))
						if (MatGraphNode* mn = st.graph.findNode(nodeId)) { mn->s = a.path; structuralEdit = true; }
				ImGui::EndMenu();
			}
		}
		if (n->type == MatNodeType::FunctionCall && !n->s.empty() && ctx.contentManager)
			if (EditorWidgets::menuItem("Open Function"))
				s_openAssetRequest = ctx.contentManager->resolveAbsolutePath(n->s);
		// Route THIS node's first output (unlit) onto the preview mesh.
		std::vector<HE::MatPinDesc> dIn, dOut;
		const std::vector<HE::MatPinDesc>* outs = &HE::matNodeDesc(n->type).outputs;
		if (n->type == MatNodeType::FunctionCall)
			if (const HE::MaterialGraph* fn = loadFunctionGraph(ctx, n->s))
			{ HE::matFunctionPins(*fn, dIn, dOut); outs = &dOut; }
		if (!st.isFunction && n->type != MatNodeType::Output && !outs->empty())
		{
			const bool on = st.previewNodeId == nodeId;
			if (EditorWidgets::menuItem("Preview This Node", nullptr, on)) togglePreviewNode = nodeId;
		}
		if (EditorWidgets::dangerMenuItem("Delete Node", deletable)) deleteNode = nodeId;
	};

	// ── Double-click a FunctionCall node → open that function's editor tab. ──
	m.onNodeDoubleClick = [&st, &ctx](int nodeId)
	{
		const MatGraphNode* n = st.graph.findNode(nodeId);
		if (n && n->type == MatNodeType::FunctionCall && !n->s.empty() && ctx.contentManager)
			s_openAssetRequest = ctx.contentManager->resolveAbsolutePath(n->s);
	};

	// ── Add-node palette (searchable; ports the original popup body). ──
	m.drawAddMenu = [&st, &ctx, &commentEdit]() -> int
	{
		int created = 0;
		const ImVec2 gp = st.geState.addMenuGraphPos;
		const float gx = gp.x, gy = gp.y;
		// The same searchable menu the HorizonCode graphs use: the best match is
		// highlighted as you type and Enter takes it, ↑/↓ move the highlight.
		// Hand-rolling the search box here is what left this menu without any of
		// that.
		const std::string q = HcEditorUtil::searchMenuBegin("##nodeSearch", "Search nodes...", 230.0f);
		ImGui::Separator();
		auto lower = [](std::string v){ std::transform(v.begin(), v.end(), v.begin(),
			[](unsigned char ch){ return (char)std::tolower(ch); }); return v; };
		auto matches = [&](const char* name, const char* cat)
		{ return q.empty() || lower(name).find(q) != std::string::npos
		      || lower(cat).find(q) != std::string::npos; };

		ImGui::BeginChild("##nodeList", ImVec2(232.0f, 300.0f), ImGuiChildFlags_None);
		// Comment boxes are pure editor chrome.
		if (matches("Comment Box", "Editor"))
		{
			ImGui::TextDisabled("Editor");
			if (HcEditorUtil::searchMenuItem("Comment Box"))
			{
				HE::MatGraphComment cbx;
				cbx.id   = st.graph.nextId++;
				cbx.text = "Comment";
				cbx.x = gx; cbx.y = gy;
				st.graph.comments.push_back(std::move(cbx));
				commentEdit = true;
				ImGui::CloseCurrentPopup();
			}
			ImGui::Spacing();
		}
		// Grouped by category in a fixed, readable order. The registry lists node
		// types roughly by the version that added them, so a category's entries
		// are NOT adjacent in it — walking it straight printed the same header
		// several times ("Input" three times over). Anything with an unlisted
		// category falls through to the tail pass below, so a new category can
		// never silently vanish from the menu.
		static const char* kCatOrder[] = {
			"Constant", "Parameter", "Input", "Texture", "Procedural",
			"Math", "Logic", "Channels", "Landscape", "Function",
		};
		// True when this node type belongs in the menu at all.
		const bool cpuOnly = cpuNodesOnly(ctx);
		auto listed = [&](const HE::MatNodeDesc& d) {
			if (cpuOnly && !HE::matCpuSupports(d.type)) return false;
			// Exactly one material Output; FunctionCall comes from the list below.
			if (d.type == MatNodeType::Output || d.type == MatNodeType::FunctionCall) return false;
			const bool fnInterface = d.type == MatNodeType::FnInput || d.type == MatNodeType::FnOutput;
			if (fnInterface && !st.isFunction) return false;
			if (d.type == MatNodeType::RvtSample) return false;   // engine-internal (Thema 333): the runtime fills its inputs
			// RVT 2.0 (Thema 335): the graph cut exists, the page driver and the global RVT switch do not yet, so a
			// placed pair would only draw an empty pool. Listed once those steps land.
			if (d.type == MatNodeType::RvtWrite || d.type == MatNodeType::RvtRead) return false;
			return matches(d.name, d.category);
		};
		const char* lastCat = "";
		auto emitCategory = [&](const char* cat) {
			for (const auto& d : HE::matNodeRegistry())
			{
				if (std::string(d.category) != cat || !listed(d)) continue;
				if (std::string(lastCat) != cat)
				{
					if (*lastCat) ImGui::Spacing();
					ImGui::TextDisabled("%s", cat);
					lastCat = cat;
				}
				if (HcEditorUtil::searchMenuItem(d.name))
				{
					created = st.graph.addNode(d.type, gx, gy);
					ImGui::CloseCurrentPopup();
				}
			}
		};
		for (const char* cat : kCatOrder) emitCategory(cat);
		// Tail pass: a category not in kCatOrder (newly added) still shows up.
		for (const auto& d : HE::matNodeRegistry())
		{
			bool known = false;
			for (const char* cat : kCatOrder)
				if (std::string(d.category) == cat) { known = true; break; }
			if (!known && listed(d)) emitCategory(d.category);
		}

		// Project-wide material functions (insert as FunctionCall).
		if (ctx.contentManager)
		{
			bool headerShown = false;
			for (const HE::UUID& fnId : ctx.contentManager->enumerateIds(HE::AssetType::MaterialFunction))
			{
				const MaterialFunctionAsset* fn = ctx.contentManager->getMaterialFunction(fnId);
				if (!fn) continue;
				const std::string fnName = std::filesystem::path(fn->path).stem().string();
				if (!matches(fnName.c_str(), "Function")) continue;
				if (st.isFunction && fn->path == st.relPath) continue; // no direct self-call
				// Only what the software renderer runs, when that is what ships.
				if (cpuOnly)
				{
					HE::MaterialGraph fg;
					bool runs = HE::materialGraphFromJson(fn->nodeGraphJson, fg);
					for (const MatGraphNode& n : fg.nodes) runs = runs && HE::matCpuSupports(n.type);
					if (!runs) continue;
				}
				if (!headerShown)
				{
					if (*lastCat) ImGui::Spacing();
					ImGui::TextDisabled("Material Functions");
					headerShown = true;
				}
				// "##fn" keeps a function named like a node type from colliding
				// with it; searchMenuItem ranks on the visible text only.
				if (HcEditorUtil::searchMenuItem(fnName + "##fn"))
				{
					const int id = st.graph.addNode(MatNodeType::FunctionCall, gx, gy);
					st.graph.findNode(id)->s = fn->path;
					created = id;
					ImGui::CloseCurrentPopup();
				}
			}
		}
		ImGui::EndChild();
		HcEditorUtil::searchMenuEnd();
		return created;
	};

	// ── Draw + interact ──────────────────────────────────────────────────────────
	// The component takes its origin from the cursor screen-pos at entry — capture the
	// same point so paste/duplicate can map the mouse into graph space afterwards.
	const ImVec2 canvasOrigin = ImGui::GetCursorScreenPos();
	// Opens where it was left (GraphViewStore.h) — view state, never the asset's.
	if (st.geState.viewKey.empty() && !st.relPath.empty()) st.geState.viewKey = "mat:" + st.relPath;
	const bool changed = GraphEditor::draw("##mat_graphcanvas", m, st.geState, avail);
	if (changed) structuralEdit = true; // add / connect / delete / move → snapshot
	// Mid-drag the node has already moved. Kept OUT of structuralEdit on
	// purpose: that means "take a snapshot and recompile", and neither belongs
	// on every frame of a drag. Dirty alone is what a peer's live view needs.
	else if (st.geState.liveEdit) st.dirty = true;

	// Per-node preview toggle (deferred out of the context-menu lambda).
	if (togglePreviewNode != 0)
	{
		st.previewNodeId = (st.previewNodeId == togglePreviewNode) ? 0 : togglePreviewNode;
		st.previewDirty = true;
	}

	// ── Keyboard: undo/redo + node clipboard (Cmd on macOS, Ctrl elsewhere). ──────
	{
		const ImGuiIO& kio = ImGui::GetIO();
		const bool mod  = kio.KeyCtrl || kio.KeySuper;
		const bool kbOk = ImGui::IsWindowHovered() && !kio.WantTextInput && !ImGui::IsAnyItemActive();
		auto& sel = st.geState.selection;
		if (kbOk && mod && ImGui::IsKeyPressed(ImGuiKey_Z))
		{
			// Undo steps back one snapshot; Shift+Z (redo) steps forward.
			const int target = kio.KeyShift ? st.undoPos + 1 : st.undoPos - 1;
			if (restoreSnapshot(st, target) && assetOk)
			{
				applyToMaterial(st, ctx); // push into the live material WITHOUT a new snapshot
				st.previewDirty = true;
			}
		}
		if (kbOk && mod && ImGui::IsKeyPressed(ImGuiKey_Y)) // redo (Ctrl+Y)
		{
			if (restoreSnapshot(st, st.undoPos + 1) && assetOk)
			{
				applyToMaterial(st, ctx);
				st.previewDirty = true;
			}
		}
		if (kbOk && mod && ImGui::IsKeyPressed(ImGuiKey_C) && !sel.empty())
		{
			const std::string payload = serializeSelection(st);
			if (!payload.empty()) s_matClipboard = payload;
		}
		if (kbOk && mod && ImGui::IsKeyPressed(ImGuiKey_X) && !sel.empty())
		{
			// Cut = copy + delete (interface nodes excluded from BOTH).
			const std::string payload = serializeSelection(st);
			if (!payload.empty())
			{
				s_matClipboard = payload;
				for (int sid : sel)
					if (const MatGraphNode* sn = st.graph.findNode(sid);
					    sn && sn->type != MatNodeType::Output &&
					    sn->type != MatNodeType::FnOutput && sn->type != MatNodeType::FnInput)
						st.graph.removeNode(sid);
				sel.clear();
				st.geState.selected = 0;
				structuralEdit = true;
			}
		}
		if (kbOk && mod && ImGui::IsKeyPressed(ImGuiKey_V) && !s_matClipboard.empty())
		{
			// Paste at the mouse when it's over the canvas, else into the visible center.
			const ImVec2 org = canvasOrigin;
			const ImVec2 mp  = kio.MousePos;
			const bool overCanvas = mp.x >= org.x && mp.x <= org.x + avail.x &&
			                        mp.y >= org.y && mp.y <= org.y + avail.y;
			const float Z = st.geState.zoom;
			const float gx = ((overCanvas ? mp.x : org.x + avail.x * 0.5f) - org.x - st.geState.pan.x) / Z;
			const float gy = ((overCanvas ? mp.y : org.y + avail.y * 0.5f) - org.y - st.geState.pan.y) / Z;
			if (pasteInto(st, s_matClipboard, gx, gy)) structuralEdit = true;
		}
		if (kbOk && mod && ImGui::IsKeyPressed(ImGuiKey_D) && !sel.empty())
		{
			// Duplicate in place (slight offset), without touching the shared clipboard.
			float mnx = FLT_MAX, mny = FLT_MAX;
			for (int sid : sel)
				if (const MatGraphNode* sn = st.graph.findNode(sid))
				{ mnx = std::min(mnx, sn->x); mny = std::min(mny, sn->y); }
			const std::string payload = serializeSelection(st);
			if (mnx != FLT_MAX && pasteInto(st, payload, mnx + 28.0f, mny + 28.0f))
				structuralEdit = true;
		}
	}
}

// ── Preview subject: primitives + every static mesh in the project/engine ──────
// A material is judged on the geometry it will actually sit on, so the preview is
// not limited to three built-in primitives. Meshes are the heavy asset type, and
// picking one from a list must not mean "the editor freezes for eight seconds":
// the list shows each mesh's on-disk size, asks before pulling a big one into
// memory, and streams it through the ContentManager's async path so the frame
// keeps running while a progress bar reports the bytes actually read.
constexpr std::uint64_t kHeavyMeshBytes = 32ull << 20; // ask for confirmation above this

std::string formatBytes(std::uint64_t b)
{
	char buf[32];
	if (b >= (1ull << 30))      std::snprintf(buf, sizeof buf, "%.1f GB", (double)b / (double)(1ull << 30));
	else if (b >= (1ull << 20)) std::snprintf(buf, sizeof buf, "%.0f MB", (double)b / (double)(1ull << 20));
	else                        std::snprintf(buf, sizeof buf, "%.0f KB", (double)b / 1024.0);
	return buf;
}

const char* kPreviewShapes[] = { "Sphere", "Cube", "Plane" };

// Name shown on the picker button: the picked mesh, or the primitive.
std::string previewSubjectLabel(const State& st)
{
	if (st.previewMeshId != HE::UUID{} && !st.previewMeshLabel.empty()) return st.previewMeshLabel;
	return kPreviewShapes[std::clamp(st.previewShape, 0, 2)];
}

// Is anything OTHER than `except`'s preview still interested in this mesh? Three
// claimants are asked here: another material tab previewing the same asset, the
// scene itself (MeshComponent / LOD level / foliage entry — collectAssetRefs knows
// them all), and any editor tab that has the mesh open as its own document (the
// Static Mesh viewer). A fourth, an AssetRef pin held elsewhere, needs no check:
// unloadAsset refuses outright while one is alive.
bool previewMeshStillNeeded(const State& except, AppContext& ctx,
                            const HE::UUID& id, const std::string& relPath)
{
	if (id == HE::UUID{}) return true; // nothing to release
	bool used = false;
	s_states.forEach([&](const std::string&, const State& other)
	{
		if (&other == &except) return;
		// Showing it, or on its way to showing it: a tab whose pick is still
		// streaming has no id yet, and dropping the asset out from under that load
		// would only make it read the file a second time.
		if (other.previewMeshId == id) used = true;
		if (!relPath.empty() && other.pendingMeshPath == relPath) used = true;
	});
	if (used) return true;
	if (ctx.world)
		for (const HE::UUID& ref : SceneSystems::collectAssetRefs(*ctx.world))
			if (ref == id) return true;
	if (ctx.contentManager && !relPath.empty())
	{
		const std::filesystem::path abs =
			std::filesystem::path(ctx.contentManager->resolveAbsolutePath(relPath)).lexically_normal();
		for (const auto& tab : ctx.tabs)
			if (!tab.assetPath.empty() &&
			    std::filesystem::path(tab.assetPath).lexically_normal() == abs)
				return true;
	}
	return false;
}

// Streams that outlived their tab: closed while the mesh was still on its way in.
// The result still lands in the ContentManager, with nobody left to adopt — or to
// let go of — it, so those paths are parked here and dropped once they arrive.
std::vector<std::string> s_orphanedMeshLoads;

void drainOrphanedMeshLoads(AppContext& ctx)
{
	if (s_orphanedMeshLoads.empty() || !ctx.contentManager) return;
	ctx.contentManager->pollAsyncResults();
	for (size_t i = 0; i < s_orphanedMeshLoads.size();)
	{
		const std::string path = s_orphanedMeshLoads[i];
		if (ctx.contentManager->isAsyncPending(path)) { ++i; continue; }
		if (ctx.contentManager->isLoaded(path))
		{
			const HE::UUID id = ctx.contentManager->loadAsset(path); // resident → map hit
			static const State kNobody{}; // not in s_states → every tab is asked
			if (id != HE::UUID{} && !previewMeshStillNeeded(kNobody, ctx, id, path))
			{
				if (ctx.renderer) ctx.renderer->InvalidateMesh(id);
				ctx.contentManager->unloadAsset(id);
			}
		}
		s_orphanedMeshLoads.erase(s_orphanedMeshLoads.begin() + i);
	}
}

// Give back a mesh this preview pulled in. Deliberately narrow: only an asset the
// preview itself loaded, and only while nobody else wants it — the editor must not
// yank a mesh out from under the scene or a second material tab. The GPU copy goes
// with it, otherwise the renderer keeps the buffers of an asset that no longer
// exists on the CPU side.
void releasePreviewMesh(State& st, AppContext& ctx)
{
	// A pick that is still streaming has no id yet — hand it to the orphan list so
	// closing the tab mid-load does not strand the megabytes it asked for.
	if (!st.pendingMeshPath.empty()) s_orphanedMeshLoads.push_back(st.pendingMeshPath);
	const HE::UUID    id      = st.previewMeshId;
	const std::string relPath = st.previewMeshPath;
	const bool        owned   = st.previewMeshOwned;
	st.previewMeshId    = HE::UUID{};
	st.previewMeshPath.clear();
	st.previewMeshLabel.clear();
	st.previewMeshOwned = false;
	st.pendingMeshPath.clear();
	st.pendingMeshLabel.clear();
	st.previewDirty     = true;
	if (!owned || id == HE::UUID{} || !ctx.contentManager) return;
	// Another material tab is showing the same mesh: hand ownership over instead of
	// stranding it. Whoever closes LAST is then the one that gives it back.
	bool handedOver = false;
	s_states.forEach([&](const std::string&, State& other)
	{
		if (handedOver || &other == &st) return;
		if (other.previewMeshId == id && !other.previewMeshOwned)
		{ other.previewMeshOwned = true; handedOver = true; }
	});
	if (handedOver) return;
	if (previewMeshStillNeeded(st, ctx, id, relPath)) return;
	if (ctx.renderer) ctx.renderer->InvalidateMesh(id);
	ctx.contentManager->unloadAsset(id); // no-op while an AssetRef pin is alive
}

// The mesh is in memory — point the preview at it. `owned` marks a load this
// preview caused, i.e. one it may undo later.
void applyPreviewMesh(State& st, AppContext& ctx, const std::string& path,
                      const std::string& label, bool owned)
{
	if (!ctx.contentManager) return;
	const HE::UUID id = ctx.contentManager->loadAsset(path); // resident by now → no disk read
	if (id == HE::UUID{}) return;
	// Re-picking the mesh this preview already owns must not silently hand it over
	// to "somebody else loaded it" — it is resident precisely BECAUSE we loaded it.
	const bool keepOwned = (st.previewMeshId == id && st.previewMeshOwned);
	if (st.previewMeshId != id) releasePreviewMesh(st, ctx); // drop the previous pick first
	st.previewMeshId    = id;
	st.previewMeshPath  = path;
	st.previewMeshLabel = label;
	st.previewMeshOwned = owned || keepOwned;
	st.previewDirty     = true;
}

void startPreviewMeshLoad(State& st, AppContext& ctx, const std::string& path, const std::string& label)
{
	if (!ctx.contentManager) return;
	// Normal, not the streaming default Low: someone is looking at a progress bar.
	HE::AsyncLoadOptions options;
	options.priority = HE::JobPriority::Normal;
	ctx.contentManager->loadAssetAsync(path, {}, options);
	st.pendingMeshPath  = path;
	st.pendingMeshLabel = label;
	st.pendingMeshStart = ImGui::GetTime();
}

// Drive an in-flight pick: register whatever the workers finished (the editor runs
// no global async pump — this panel is the only thing streaming) and adopt the mesh
// once it has landed. A failed load clears the pending state instead of hanging on it.
void tickPreviewMeshLoad(State& st, AppContext& ctx)
{
	drainOrphanedMeshLoads(ctx);
	if (st.pendingMeshPath.empty() || !ctx.contentManager) return;
	ctx.contentManager->pollAsyncResults();
	if (ctx.contentManager->isAsyncPending(st.pendingMeshPath)) return;
	// This load was started BECAUSE the asset was absent → the preview owns it.
	const std::string path = st.pendingMeshPath, label = st.pendingMeshLabel;
	st.pendingMeshPath.clear();
	st.pendingMeshLabel.clear();
	applyPreviewMesh(st, ctx, path, label, /*owned=*/true);
}

// The button + its searchable popup. Sets the primitive, adopts a resident mesh
// straight away, or routes a heavy one through the confirmation dialog.
void drawPreviewSubjectPicker(State& st, AppContext& ctx, float width)
{
	const std::string cur = previewSubjectLabel(st);
	if (ImGui::Button((cur + "##previewSubject").c_str(), ImVec2(width, 0)))
		ImGui::OpenPopup("##previewSubjectPopup");
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Preview geometry — a primitive, or any static mesh\n"
		                  "from this project or the engine's default content.");
	if (!ImGui::BeginPopup("##previewSubjectPopup")) return;

	const std::string q = HcEditorUtil::searchMenuBegin("##meshSearch", "Search meshes…", 250.0f);
	auto matches = [&q](const std::string& s)
	{
		if (q.empty()) return true;
		std::string low = s;
		std::transform(low.begin(), low.end(), low.begin(),
		               [](unsigned char c) { return (char)std::tolower(c); });
		return low.find(q) != std::string::npos;
	};

	// Scanned once per popup-open, not per frame: this walks the whole content tree
	// and stats every .hasset — fine occasionally, silly at 60 Hz.
	static std::vector<HcEditorUtil::ClassRef> s_engineMeshes, s_projectMeshes;
	if (ImGui::IsWindowAppearing())
	{
		s_engineMeshes.clear();
		s_projectMeshes.clear();
		for (auto& m : HcEditorUtil::listAssets(ctx.contentManager, HE::AssetType::StaticMesh))
			(m.path.rfind("Engine/", 0) == 0 ? s_engineMeshes : s_projectMeshes).push_back(std::move(m));
		auto byLabel = [](const HcEditorUtil::ClassRef& a, const HcEditorUtil::ClassRef& b)
		{ return a.label < b.label; };
		std::sort(s_engineMeshes.begin(),  s_engineMeshes.end(),  byLabel);
		std::sort(s_projectMeshes.begin(), s_projectMeshes.end(), byLabel);
	}

	ImGui::BeginChild("##subjectList", ImVec2(300.0f, 340.0f));
	ImGui::TextDisabled("Primitives");
	for (int i = 0; i < 3; ++i)
		if (matches(kPreviewShapes[i]) && HcEditorUtil::searchMenuItem(kPreviewShapes[i]))
		{
			st.previewShape = i;
			releasePreviewMesh(st, ctx); // back to a primitive → the mesh can go
			ImGui::CloseCurrentPopup();
		}

	auto section = [&](const char* title, const std::vector<HcEditorUtil::ClassRef>& list)
	{
		bool header = false;
		for (const auto& m : list)
		{
			if (!matches(m.label)) continue;
			if (!header) { ImGui::Spacing(); ImGui::TextDisabled("%s", title); header = true; }
			const bool heavy    = m.bytes >= kHeavyMeshBytes;
			const bool resident = ctx.contentManager && ctx.contentManager->isLoaded(m.path);
			if (HcEditorUtil::searchMenuItem(m.label + "##" + m.path))
			{
				// Already in memory (the scene or another tab uses it): nothing to
				// load, nothing to warn about, and nothing this preview may release.
				if (resident)   applyPreviewMesh(st, ctx, m.path, m.label, /*owned=*/false);
				else if (heavy) { st.confirmMeshPath  = m.path;
				                  st.confirmMeshLabel = m.label;
				                  st.confirmMeshBytes = m.bytes; }
				else            startPreviewMeshLoad(st, ctx, m.path, m.label);
				ImGui::CloseCurrentPopup();
			}
			// The weight of the pick, BEFORE making it — heavy ones are called out.
			const std::string size = formatBytes(m.bytes);
			ImGui::SameLine(ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(size.c_str()).x - 4.0f);
			if (heavy) ImGui::TextColored(ImVec4(0.95f, 0.72f, 0.30f, 1.0f), "%s", size.c_str());
			else       ImGui::TextDisabled("%s", size.c_str());
		}
	};
	section("Engine",  s_engineMeshes);
	section("Project", s_projectMeshes);
	if (s_engineMeshes.empty() && s_projectMeshes.empty())
	{
		ImGui::Spacing();
		ImGui::TextDisabled("(no static meshes found)");
	}
	ImGui::EndChild();
	HcEditorUtil::searchMenuEnd();
	ImGui::EndPopup();
}

// "That mesh is big" confirmation. Drawn at window scope, not inside the picker
// popup — that one is long closed by the time the user answers.
void drawHeavyMeshConfirm(State& st, AppContext& ctx)
{
	if (st.confirmMeshPath.empty()) return;
	constexpr const char* kId = "Load heavy mesh?";
	if (!ImGui::IsPopupOpen(kId)) ImGui::OpenPopup(kId);
	if (!ImGui::BeginPopupModal(kId, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
	{
		// The first line quotes a mesh NAME, and asset names are as long as whoever
		// exported them felt like making them. This dialog auto-resizes, so an
		// unwrapped name does not get clipped — it drags the whole dialog out to the
		// width of the name, buttons stranded at the bottom left of a banner. The
		// wrap column is absolute for the same reason it cannot be the window edge:
		// in an auto-fitting window "the right edge" is decided by the very text
		// being measured. The column sits wide of the three hand-broken lines below,
		// so those keep the breaks they were written with.
		EditorWidgets::WrapText wrap(ImGui::GetFontSize() * 45.0f);
		HE::Ed::Help::Scope helpScope("Material Preview");

		ImGui::Text("\"%s\" is %s on disk.", st.confirmMeshLabel.c_str(),
		            formatBytes(st.confirmMeshBytes).c_str());
		ImGui::TextDisabled("Loading it keeps the whole mesh in memory and uploads it to the GPU.\n"
		                    "The editor stays responsive — the read runs in the background and the\n"
		                    "preview shows its progress.");
		ImGui::Spacing();
		if (EditorWidgets::primaryButton("Load"))
		{
			startPreviewMeshLoad(st, ctx, st.confirmMeshPath, st.confirmMeshLabel);
			st.confirmMeshPath.clear();
			ImGui::CloseCurrentPopup();
		}
		ImGui::SameLine();
		if (EditorWidgets::cancelButton("Cancel"))
		{
			st.confirmMeshPath.clear();
			ImGui::CloseCurrentPopup();
		}
	}
	ImGui::EndPopup();
}
} // namespace

namespace MaterialEditorPanel
{
bool isMaterialAsset(const std::string& path)
{
	// Called every frame for the active tab (dispatch), so the header sniff is cached —
	// but in the SHARED EditorAssetTypeCache, which the Content Browser invalidates on
	// delete/rename/refresh. A per-panel cache could never be invalidated and kept
	// answering with the type of an asset that had since been deleted at that path.
	return EditorAssetTypeCache::is(path, HE::AssetType::Material);
}

bool isMaterialFunctionAsset(const std::string& path)
{
	return EditorAssetTypeCache::is(path, HE::AssetType::MaterialFunction);
}

CollabDocSync::DocBindings collabDocs(const std::string& assetPath)
{
	State* st = s_states.find(assetPath);
	if (!st || !st->loaded) return {};
	// An instance has no graph: its overrides and switches are fields of the asset
	// itself and travel with the whole-file autosave (about a second behind).
	if (st->isInstance) return {};
	CollabDocSync::DocBindings out;
	// A peer's edit invalidates the preview render and the generated shader —
	// both are derived from the graph and neither notices on its own.
	out.push_back({ CollabDocSync::Scope::Primary,
	                CollabDocSync::forMaterialGraph(st->graph,
	                    [st]() { st->peerEdited = true; st->previewDirty = true; }),
	                &st->collabMirror });
	return out;
}

void forgetFunctionGraph(const std::string& contentPath)
{
	s_fnGraphCache.erase(contentPath);
}

bool isDirty(const std::string& assetPath) { return s_states.dirty(assetPath); }

bool reloadFromDisk(const std::string& assetPath)
{
	// A collaboration peer's change just landed in the file. Dropping `loaded`
	// makes the next frame re-read it while the rest of the State — view, camera,
	// undo — survives. The dirty flag is cleared deliberately: while a peer holds
	// the asset's lock this panel is read-only anyway, so anything "unsaved" here
	// is stale, not precious.
	auto* st = s_states.find(assetPath);
	if (!st) return false;
	st->loaded = false;
	st->dirty = false;
	// The mirror describes the document that is about to be replaced. Leaving
	// it would make the first diff after the reload report the difference
	// between the peer's file and our old graph as OUR edit.
	st->collabMirror = {};
	// The graph the undo stack was taken from is about to be replaced too.
	dropUndoHistory(*st);
	st->peerEdited = false;   // the file is newer than any batch
	if (st->isFunction) s_fnGraphCache.erase(st->relPath);
	return true;
}


// ── Addressed content-relatively (the MCP material tools) ───────────────────
// This panel's states are keyed by the tab bar's ABSOLUTE path; MCP addresses
// assets content-relatively. So the lookup is a walk on State::relPath, the same
// shape InputAssetPanel and UIEditorPanel have and for the same reason: two
// conventions, one of which is the tab bar's and not ours to change.
// Deliberately NOT keyed on `loaded` — after a reload that flag is false while
// the tab still holds the asset.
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
	// Exactly what reloadFromDisk does, and the comment there explains every
	// line: drop `loaded` so the next frame re-reads, clear the dirty mark (a
	// refusal upstream means there was nothing precious in it) and drop the
	// collab mirror so the first diff after the reload does not report the file's
	// own content as our edit.
	st->loaded = false;
	st->dirty  = false;
	st->collabMirror = {};
	dropUndoHistory(*st);
	st->peerEdited = false;
	if (st->isFunction) s_fnGraphCache.erase(st->relPath);
	return true;
}

void appendDirtyPaths(std::vector<std::string>& out) { s_states.appendDirtyPaths(out); }

void appendSnapshots(AppContext& ctx, std::vector<HE::Ed::AssetSnapshotSource>& out)
{
	ContentManager* cm = ctx.contentManager;
	if (!cm) return;
	s_states.forEach([&](const std::string&, State& st) {
		if (!st.dirty || st.relPath.empty()) return;
		out.push_back({ cm->resolveSavePath(st.relPath), [cm, &st](const std::string& dest) {
			// Every committed edit has already gone through applyToMaterial, so the
			// live asset carries the generated shader; what it may lack is a node
			// dragged mid-frame (liveEdit marks dirty without regenerating), so the
			// graph comes from the tab. A COPY, and no applyToMaterial here: that
			// recompiles and re-derives every instance, which a timer must not do.
			if (st.isFunction)
			{
				const MaterialFunctionAsset* fn = cm->getMaterialFunction(st.materialId);
				if (!fn) return false;
				MaterialFunctionAsset copy = *fn;
				copy.nodeGraphJson = HE::materialGraphToJson(st.graph);
				return cm->writeAssetTo(copy, dest);
			}
			const MaterialAsset* mat = cm->getMaterial(st.materialId);
			if (!mat) return false;
			MaterialAsset copy = *mat;
			// An instance has no graph: its state is the asset.
			if (!st.isInstance) copy.nodeGraphJson = HE::materialGraphToJson(st.graph);
			return cm->writeAssetTo(copy, dest);
		} });
	});
}
void forget(const std::string& assetPath) { s_states.forget(assetPath); }

void releasePreviewAssets(AppContext& ctx, const std::string& assetPath)
{
	if (State* st = s_states.find(assetPath)) releasePreviewMesh(*st, ctx);
	// EditorUI calls this for EVERY closing tab, whatever its type — the cheapest
	// regular pump there is for loads whose tab is already gone.
	drainOrphanedMeshLoads(ctx);
}

bool save(AppContext& ctx, const std::string& assetPath)
{
	State* st = s_states.find(assetPath);
	// A tab this panel never opened has nothing to write — the caller asks every
	// panel about every path, so "not mine" must read as success.
	if (!st || !st->dirty) return true;
	return saveToDisk(*st, ctx, assetPath);
}

std::string takeOpenRequest()
{
	std::string r = std::move(s_openAssetRequest);
	s_openAssetRequest.clear();
	return r;
}

// Material-INSTANCE editor pane: one row per parent parameter (override checkbox +
// typed widget honoring slider metadata + tooltip), grouped like the central panel,
// plus the parent's static switches (overriding one REBUILDS this instance's shader —
// its own permutation; that recompile is the feature, not an accident).
bool drawInstanceOverridePanel(AppContext& ctx, State& st, MaterialAsset& inst)
{
	bool valueEdit = false, structureEdit = false;
	auto ovIndex = [&](const std::string& nm) -> int
	{
		for (size_t i = 0; i < inst.instanceOverriddenParams.size(); ++i)
			if (inst.instanceOverriddenParams[i] == nm) return (int)i;
		return -1;
	};

	ImGui::TextDisabled("Parameter Overrides");
	ImGui::SameLine();
	ImGui::TextDisabled("(checked = this instance's own value)");
	ImGui::Separator();

	// Same grouping as the master's panel, from the synced metadata arrays.
	std::vector<std::string> groupOrder;
	auto groupOf = [&](size_t i) -> std::string
	{ return i < inst.graphParamGroups.size() ? inst.graphParamGroups[i] : std::string(); };
	std::set<std::string> seenGroups;
	for (size_t i = 0; i < inst.graphParamNames.size(); ++i)
		if (seenGroups.insert(groupOf(i)).second)
			groupOrder.push_back(groupOf(i));
	std::stable_sort(groupOrder.begin(), groupOrder.end(),
		[](const std::string& a, const std::string& b){ return a.empty() && !b.empty(); });

	for (const std::string& grp : groupOrder)
	{
		if (!grp.empty()) { ImGui::Spacing(); ImGui::SeparatorText(grp.c_str()); }
		for (size_t i = 0; i < inst.graphParamNames.size(); ++i)
		{
			if (groupOf(i) != grp) continue;
			if (i * 4 + 3 >= inst.shaderParamData.size()) continue;
			const std::string& nm = inst.graphParamNames[i];
			float* v = &inst.shaderParamData[i * 4];
			const auto kind = i < inst.graphParamTypes.size()
				? static_cast<HE::MatParamKind>(inst.graphParamTypes[i]) : HE::MatParamKind::Float;
			ImGui::PushID((int)i);
			const int ovIdx = ovIndex(nm);
			bool ov = ovIdx >= 0;
			if (ImGui::Checkbox("##ov", &ov))
			{
				if (ov) inst.instanceOverriddenParams.push_back(nm);
				else    inst.instanceOverriddenParams.erase(
					        inst.instanceOverriddenParams.begin() + ovIdx);
				structureEdit = true; // un-override → value falls back to the parent (sync)
			}
			ImGui::SameLine();
			ImGui::BeginDisabled(!ov);
			ImGui::SetNextItemWidth(190.0f);
			switch (kind)
			{
				case HE::MatParamKind::Color: ImGui::ColorEdit3("##v", v, ImGuiColorEditFlags_Float); break;
				case HE::MatParamKind::Vec2:  ImGui::DragFloat2("##v", v, 0.01f); break;
				case HE::MatParamKind::Vec4:  ImGui::DragFloat4("##v", v, 0.01f); break;
				case HE::MatParamKind::Bool:
				{
					bool on = v[0] > 0.5f;
					if (ImGui::Checkbox("##v", &on)) { v[0] = on ? 1.0f : 0.0f; valueEdit = true; }
					break;
				}
				default: // Float — bounded slider when the parent authored a range
				{
					const float mn = i * 2 + 1 < inst.graphParamMinMax.size() ? inst.graphParamMinMax[i*2]   : 0.0f;
					const float mx = i * 2 + 1 < inst.graphParamMinMax.size() ? inst.graphParamMinMax[i*2+1] : 0.0f;
					if (mn < mx) ImGui::SliderFloat("##v", v, mn, mx);
					else         ImGui::DragFloat("##v", v, 0.01f);
					break;
				}
			}
			if (ImGui::IsItemDeactivatedAfterEdit()) valueEdit = true;
			ImGui::EndDisabled();
			ImGui::SameLine();
			ImGui::TextUnformatted(nm.empty() ? "param" : nm.c_str());
			if (i < inst.graphParamTooltips.size() && !inst.graphParamTooltips[i].empty())
			{
				ImGui::SameLine(0.0f, 0.0f);
				paramGlyph("##ptip", true);
				// Same author-written sentence as on the master's parameter rows,
				// the same fixed wrap column and the same asked-as-a-question
				// BeginTooltip, so the two read alike in every respect.
				if (ImGui::IsItemHovered())
				{
					if (ImGui::BeginTooltip())
					{
						{
							EditorWidgets::WrapText wrap(ImGui::GetFontSize() * 35.0f);
							ImGui::TextUnformatted(inst.graphParamTooltips[i].c_str());
						}
						ImGui::EndTooltip();
					}
				}
			}
			ImGui::PopID();
		}
	}

	// ── Static switches: overriding one bakes a different permutation. ──
	bool switchEdit = false;
	if (!st.parentSwitches.empty())
	{
		ImGui::Spacing();
		ImGui::SeparatorText("Static Switches");
		ImGui::TextDisabled("(compile-time — toggling rebuilds this instance's shader)");
		for (const auto& [swName, swDefault] : st.parentSwitches)
		{
			ImGui::PushID(swName.c_str());
			int idx = -1;
			for (size_t i = 0; i < inst.instanceSwitchNames.size(); ++i)
				if (inst.instanceSwitchNames[i] == swName) { idx = (int)i; break; }
			bool ov = idx >= 0;
			if (ImGui::Checkbox("##sov", &ov))
			{
				if (ov)
				{
					inst.instanceSwitchNames.push_back(swName);
					inst.instanceSwitchValues.push_back(swDefault ? 1 : 0);
				}
				else
				{
					inst.instanceSwitchNames.erase(inst.instanceSwitchNames.begin() + idx);
					inst.instanceSwitchValues.erase(inst.instanceSwitchValues.begin() + idx);
				}
				switchEdit = true;
			}
			ImGui::SameLine();
			bool val = idx >= 0 ? inst.instanceSwitchValues[idx] != 0 : swDefault;
			ImGui::BeginDisabled(idx < 0 && !ov);
			if (ImGui::Checkbox(swName.c_str(), &val) && idx >= 0)
			{
				inst.instanceSwitchValues[idx] = val ? 1 : 0;
				switchEdit = true;
			}
			ImGui::EndDisabled();
			ImGui::PopID();
		}
	}

	if (structureEdit || switchEdit)
		ctx.contentManager->syncMaterialInstance(st.materialId); // re-derive from the parent
	if (valueEdit || structureEdit || switchEdit)
	{
		st.dirty = true;
		st.lastGlsl = inst.customShaderFragGlsl; // shader view follows permutation changes
		return true;
	}
	return false;
}

void render(AppContext& ctx, const std::string& assetPath,
            const ImVec2& pos, const ImVec2& size)
{
	State& st = stateFor(assetPath, ctx);

	// A peer's batch landed since the last frame. Before `mat` / `fnAsset` below are
	// fetched, not after: regenerating can load a function graph this editor has not
	// seen yet (a FunctionCall the peer just added), and a load may move the asset
	// the pointers would point into. The local edit path regenerates at the end of
	// the frame, after their last use.
	if (st.peerEdited)
	{
		st.peerEdited = false;
		const bool hasAsset = ctx.contentManager && (st.isFunction
			? ctx.contentManager->getMaterialFunction(st.materialId) != nullptr
			: ctx.contentManager->getMaterial(st.materialId) != nullptr);
		if (hasAsset && !st.isInstance)
		{
			regenerateMaterial(st, ctx);
			dropUndoHistory(st);
			pushUndo(st);
		}
		st.previewDirty = true;
	}

	ImGui::SetNextWindowPos(pos);
	ImGui::SetNextWindowSize(size);
	ImGui::Begin("##MaterialGraphTab", nullptr,
		ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
		ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus |
		ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

	MaterialAsset* mat = (!st.isFunction && ctx.contentManager)
		? ctx.contentManager->getMaterialMutable(st.materialId) : nullptr;
	MaterialFunctionAsset* fnAsset = (st.isFunction && ctx.contentManager)
		? ctx.contentManager->getMaterialFunctionMutable(st.materialId) : nullptr;
	const bool assetOk = mat || fnAsset;

	// ── Toolbar ───────────────────────────────────────────────────────────────
	// Was a text run followed by five controls placed with hand-tuned offsets
	// (610 / 480 / 330 / 250 / 140 px from the right edge) that only lined up at
	// one panel width and overlapped each other at any smaller one. Now the same
	// strip the Scene viewport and Source Control use, laid out by measurement.
	bool headerEdit = false;
	{
		namespace T = EditorToolbar;
		T::Bar bar;

		T::assetHeader(bar, assetPath, st.dirty);
		// Folder, then Save: the two things every asset tab opens with. The right
		// edge belongs to the view switch.
		if (T::saveButton(bar, assetOk, /*atLeft=*/true)) saveToDisk(st, ctx, assetPath);

		// Graph|Overrides / Shader-code toggle for the right pane, at the right
		// edge. A function has no shader of its own, so it has no second view
		// either. Declared before the wells to its left so they know how much
		// room is theirs.
		if (!st.isFunction)
		{
			const char* graphLabel = st.isInstance ? "Overrides" : "Graph";
			bar.rightGroup(bar.labelGroupWidth({ graphLabel, "Shader Code" }));
			if (bar.item("##vgraph", T::iconLayers, graphLabel,
			             st.viewMode == 0, true,
			             st.isInstance ? "The values this instance overrides"
			                           : "The node graph"))
			{
				st.viewMode = 0;
			}
			if (bar.item("##vcode", T::iconCode, "Shader Code", st.viewMode == 1, true,
			             "The generated shader source"))
			{
				st.viewMode = 1;
			}
			bar.endGroup();
		}

		// Shader complexity gauge (updated on every regenerate). The tab already
		// says what kind of material this is, so there is no "material graph"
		// badge in front of it.
		if (!st.isFunction && !st.complexity.empty())
		{
			bar.group();
			bar.readout(nullptr, st.complexity.c_str(), T::kFgDim);
			bar.endGroup();
		}

		// Blend mode — a MATERIAL-level setting (it changes the Output node's pins
		// and which render pass the material uses), so it belongs to the bar and
		// not to the canvas. A cell with a popup rather than an inline combo: the
		// cutoff only exists for Masked, and a control that appears and disappears
		// mid-row is what made the old offsets impossible to get right.
		MatGraphNode* outN = nullptr;
		if (!st.isFunction && !st.isInstance)
		{
			for (auto& n : st.graph.nodes)
				if (n.type == MatNodeType::Output) { outN = &n; break; }
		}
		if (outN)
		{
			static const char* kBlend[] = { "Opaque", "Masked", "Translucent" };
			const int bmCur = std::clamp(static_cast<int>(outN->p[1]), 0, 2);

			bar.group();
			// Not the eye: in the widget designer the eye is the state preview.
			if (bar.item("##blend", T::iconCircle, kBlend[bmCur], false, true,
			             "Opaque: solid (no Opacity pin)\n"
			             "Masked: OpacityMask pin — fragments below Clip discard\n"
			             "Translucent: Opacity pin — sorted alpha-blend pass"))
			{
				ImGui::OpenPopup("##blendPopup");
			}
			bar.endGroup();

			if (ImGui::BeginPopup("##blendPopup"))
			{
				HE::Ed::Help::Scope helpScope("Material Settings");
				for (int i = 0; i < 3; ++i)
				{
					if (!ImGui::Selectable(kBlend[i], i == bmCur)) continue;
					outN->p[1] = static_cast<float>(i);
					// A sane default cutoff, or Masked would discard everything.
					if (i == 1 && outN->p[2] <= 0.0f) outN->p[2] = 0.5f;
					headerEdit = true;
				}
				if (bmCur == 1)
				{
					ImGui::Separator();
					ImGui::SetNextItemWidth(120.0f);
					ImGui::DragFloat("Clip", &outN->p[2], 0.01f, 0.01f, 1.0f);
					headerEdit |= ImGui::IsItemDeactivatedAfterEdit();
					EditorWidgets::helpForLabel("Clip");
				}
				if (bmCur == 2)
				{
					// Which translucent draws come later: foam lying on water needs a higher
					// priority than the water, whatever their distances say.
					ImGui::Separator();
					ImGui::SetNextItemWidth(120.0f);
					ImGui::DragInt("Sort Priority", &outN->sortPriority, 0.1f,
					               HE::kMatMinSortPriority, HE::kMatMaxSortPriority);
					headerEdit |= ImGui::IsItemDeactivatedAfterEdit();
					EditorWidgets::helpForLabel("Sort Priority");
				}
				ImGui::EndPopup();
			}

			// Tessellation — exists only while the Displacement pin is wired, which is
			// also the only time its settings reach the shader. The cell turns amber
			// where the pin has no effect (a backend without tessellation, or a UI
			// material), so a flat preview reads as "not here", not as a broken graph.
			if (displacementLink(st.graph, outN->id))
			{
				const bool uiDomain  = outN->p[3] > 0.5f;
				const bool tessHere  = ctx.renderer && ctx.renderer->SupportsTessellation();
				const bool effective = tessHere && !uiDomain;
				const bool truncated = displacementSourceType(st.graph, outN->id) != MatPinType::Float;
				const char* backend  = backendLabel(ctx.backend);
				char tip[256];
				if (uiDomain)
					std::snprintf(tip, sizeof(tip), "Displacement is ignored: a User Interface material is never tessellated");
				else if (!tessHere)
					std::snprintf(tip, sizeof(tip), "Displacement has no effect on %s (no tessellation): the mesh draws flat", backend);
				else
					std::snprintf(tip, sizeof(tip), "Displacement pin: tessellation settings (tessellated on %s)", backend);

				bar.group();
				const bool open = effective
					? bar.item("##tess", T::iconMountain, "Tessellation", false, true, tip)
					: bar.itemTinted("##tess", T::iconWarning, "Tessellation", T::kWarn, true, tip);
				if (open) ImGui::OpenPopup("##tessPopup");
				bar.endGroup();

				if (ImGui::BeginPopup("##tessPopup"))
				{
					HE::Ed::Help::Scope helpScope("Material Settings");
					{
						EditorWidgets::WrapText wrap(ImGui::GetFontSize() * 22.0f);
						if (uiDomain)
							ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(T::kWarn),
								"A User Interface material ignores the Displacement pin.");
						else if (!tessHere)
							ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(T::kWarn),
								"Not tessellated on %s: the pin has no effect here and the "
								"preview shows the flat mesh. It deforms on backends with "
								"tessellation.", backend);
						else
							ImGui::TextDisabled("Tessellated on %s. Height in metres along the "
							                    "surface normal.", backend);
						// A note, not a warning: the registry types every Math node as a
						// vector, so texture × scale (the usual height graph) lands here
						// too, and there x is what was meant.
						if (truncated)
							ImGui::TextDisabled("Displacement is one number: of the wired "
							                    "vector only the first component (x, or red "
							                    "of a texture) is used.");
					}
					ImGui::Separator();
					// Committed edits go through matSanitizeTess, so the node holds what
					// the shader bakes (Fade Far above Fade Near, factor in 1..64).
					HE::MatTessSettings& t = outN->tess;
					bool tessEdit = false;
					ImGui::SetNextItemWidth(120.0f);
					ImGui::DragFloat("Max Factor", &t.maxFactor, 0.1f, 1.0f, HE::kMatTessMaxFactor, "%.0f");
					tessEdit |= ImGui::IsItemDeactivatedAfterEdit();
					EditorWidgets::helpForLabel("Max Factor");
					ImGui::SetNextItemWidth(120.0f);
					ImGui::DragFloat("Fade Near", &t.fadeNear, 0.1f, 0.0f, 10000.0f, "%.1f m");
					tessEdit |= ImGui::IsItemDeactivatedAfterEdit();
					EditorWidgets::helpForLabel("Fade Near");
					ImGui::SetNextItemWidth(120.0f);
					ImGui::DragFloat("Fade Far", &t.fadeFar, 0.1f, 0.0f, 10000.0f, "%.1f m");
					tessEdit |= ImGui::IsItemDeactivatedAfterEdit();
					EditorWidgets::helpForLabel("Fade Far");
					ImGui::SetNextItemWidth(120.0f);
					ImGui::DragFloat("Max Displacement", &t.maxDisplacement, 0.005f, 0.0f, 100.0f, "%.3f m");
					tessEdit |= ImGui::IsItemDeactivatedAfterEdit();
					EditorWidgets::helpForLabel("Max Displacement");
					if (tessEdit)
					{
						t = HE::matSanitizeTess(t);
						headerEdit = true;
					}
					ImGui::EndPopup();
				}
			}
		}

		if (st.isInstance && mat)
		{
			bar.group();
			if (bar.item("##openparent", T::iconFolder, "Parent", false, true,
			             "Open the material this instance derives from")
			    && ctx.contentManager)
			{
				s_openAssetRequest = ctx.contentManager->resolveAbsolutePath(
					mat->parentMaterialPath);
			}
			bar.endGroup();
		}

		// The software renderer's verdict on the graph as it stands.
		if (cpuNodesOnly(ctx) && !st.isInstance)
		{
			const std::string json = HE::materialGraphToJson(st.graph);
			if (json != st.cpuCheckJson)
			{
				st.cpuCheckJson  = json;
				st.cpuCheckError = cpuRefusal(st, ctx);
			}
			bar.group();
			if (st.cpuCheckError.empty())
				bar.item("##cpu", T::iconCheck, "Software", false, true,
				         "Every node runs on the software renderer this project ships with");
			else
				bar.itemTinted("##cpu", T::iconWarning, "Software", T::kWarn, true,
				               ("The software renderer cannot run " + st.cpuCheckError +
				                " — a widget with this material draws its plain surface").c_str());
			bar.endGroup();
		}

		if (!assetOk) bar.label("Asset could not be loaded", T::kBad);
	}

	// Edit flags — both columns contribute; applied once at the end.
	bool structuralEdit = false; // connect/disconnect/add/delete → apply immediately
	bool paramEdit      = false; // committed inline widget edit → apply
	bool panelEdit      = false; // committed edit in the side properties panel
	bool commentEdit    = false; // comment box moved/resized/renamed → persist (no shader change)
	int  deleteNode     = 0;
	if (headerEdit) paramEdit = true; // blend-mode change in the header → regenerate

	// ── Left column: material preview (top) + properties panel (scrollable) ──────
	const float leftW = 300.0f;
	ImGui::BeginChild("##matLeft", ImVec2(leftW, 0), ImGuiChildFlags_Borders);
	{
		// 300 px of column, and what it shows are node names ("Previewing: Landscape
		// Layer Blend") and section notes — lines that are routinely wider than the
		// column. Clipped, the reader gets "Previewing: Landscape La" with nothing
		// to say a word was lost, which is the same defect as the sideways scrollbar
		// and only harder to notice. The guard sits on the child and not on the tab
		// window because the wrap position belongs to whichever window pushed it: it
		// does not reach into a child, which is also what keeps it away from the
		// node canvas on the right, where wrapping would wreck the node layout.
		EditorWidgets::WrapText wrap;

		// Adopt a mesh that finished streaming (and pump the loader) before anything
		// below reads previewMeshId.
		tickPreviewMeshLoad(st, ctx);
		ImGui::TextDisabled("Preview");
		// Preview subject: the built-in primitives (sphere shows curvature, cube face
		// seams, plane UVs) plus every static mesh in the project and engine content.
		constexpr float kSubjectW = 140.0f;
		ImGui::SameLine(std::max(60.0f, ImGui::GetContentRegionAvail().x - kSubjectW));
		drawPreviewSubjectPicker(st, ctx, kSubjectW);
		ImGui::BeginChild("##matPreview", ImVec2(0, 240), ImGuiChildFlags_Borders);
		{
			// Live material preview: a sphere shaded with THIS material, rendered
			// offscreen (transparent background) and composited over a gradient — an
			// orbit camera you drag to rotate and wheel to zoom, like a mini viewport.
			const ImVec2 org = ImGui::GetCursorScreenPos();
			const ImVec2 av  = ImGui::GetContentRegionAvail();
			ImDrawList* pdl = ImGui::GetWindowDrawList();
			// Vertical gradient backdrop. Deliberately NOT warmed with the rest of
			// the editor chrome: this is the surface a material's own colour is
			// judged against, and a warm backdrop would bias every albedo read
			// against it. A neutral studio grey is the whole point.
			pdl->AddRectFilledMultiColor(org, ImVec2(org.x + av.x, org.y + av.y),
				IM_COL32(58, 62, 74, 255), IM_COL32(58, 62, 74, 255),
				IM_COL32(22, 24, 30, 255), IM_COL32(22, 24, 30, 255));

			const int px = (int)std::min(av.x, av.y);
			if (px != st.previewPx) { st.previewPx = px; st.previewDirty = true; }
			// The preview target is shared across material tabs, so re-render whenever the
			// last-drawn material isn't ours (e.g. after a tab switch), plus on any local
			// change (camera/size/material edit). Reuse the handle otherwise.
			static HE::UUID s_lastPreviewMat{};
			if (s_lastPreviewMat != st.materialId) st.previewDirty = true;
			// Time-driven material: the picture it showed last frame is already
			// out of date. The editor draws every frame (no event-driven idle),
			// so marking it dirty here is all it takes to keep it running.
			if (st.previewAnimated) st.previewDirty = true;
			// The clock the preview's Time input reads — the UI clock, which runs
			// from the editor's start like the scene's engine seconds do.
			const float previewClock = static_cast<float>(ImGui::GetTime());
			// What this tab SHOWS is the canvas graph, and that graph is allowed to have no
			// counterpart on the asset yet: a material created in the Content Browser is born
			// with nothing but its META chunk, so the default graph stateFor() builds lives
			// only in this tab until the first edit writes it. Previews resolve out of
			// MaterialAsset::customShaderFragGlsl — so for such a material the renderer had
			// NOTHING to draw, which is why the preview stayed empty until a node was added,
			// deleted or moved: that edit was the first thing to bake a shader into the asset.
			// Generate from the canvas graph for the render instead, exactly like the per-node
			// preview below — the asset itself stays untouched until a real edit.
			const bool noBakedShader = mat && mat->customShaderFragGlsl.empty();
			if (st.previewDirty && !st.isFunction && mat && ctx.renderer && ctx.contentManager &&
			    st.materialId != HE::UUID{} && px >= 32)
			{
				// Per-node preview: route the flagged node's first output straight into an
				// UNLIT BaseColor on a COPY of the graph. Either source is swapped into the
				// material just for this render. Pipelines are cached by source hash, so the
				// variants coexist and swapping back costs nothing.
				bool swapped = false;
				std::string origGlsl; std::vector<float> origData;
				std::vector<std::string> origTex, origLayers;
				if (st.previewNodeId != 0 && !st.graph.findNode(st.previewNodeId))
					st.previewNodeId = 0; // node got deleted → fall back to the material
				if (st.previewNodeId != 0 || noBakedShader)
				{
					HE::MaterialGraph pg = st.graph;
					int outId = 0;
					for (auto& nn : pg.nodes)
						if (nn.type == MatNodeType::Output) { outId = nn.id; break; }
					if (outId && st.previewNodeId != 0)
					{
						pg.findNode(outId)->p[0] = 0.0f; // unlit — the raw node value, unshaded
						for (int pin = 0; pin < 5; ++pin) pg.disconnectInput(outId, pin);
						pg.connect(st.previewNodeId, 0, outId, 0);
					}
					HE::MatFunctionLoader loader = [&ctx](const std::string& path)
					{ return loadFunctionGraph(ctx, path); };
					const HE::MatShaderGen pgen = outId ? HE::generateFragment(pg, loader)
					                                    : HE::MatShaderGen{};
					if (!pgen.glsl.empty())
					{
						origGlsl   = mat->customShaderFragGlsl;
						origData   = mat->shaderParamData;
						origTex    = mat->graphTexturePaths;
						origLayers = mat->graphLayerNames; // restored too — a node preview
						                                   // must not eat a landscape
						                                   // material's paint-layer list
						mat->customShaderFragGlsl = pgen.glsl;
						mat->shaderParamData.clear();
						for (const auto& slot : pgen.params)
							mat->shaderParamData.insert(mat->shaderParamData.end(),
							                            slot.value, slot.value + 4);
						mat->graphTexturePaths = pgen.textures;
						mat->graphLayerNames   = pgen.layerNames;
						swapped = true;
					}
				}
				// Asked of the text the GPU is about to run (the swapped-in source
				// for a node preview): fragment, WPO vertex and displacement stage. The
				// last only moves where the backend tessellates; elsewhere a Time-driven
				// height would re-render the same flat ball every frame.
				const bool tessHere = ctx.renderer->SupportsTessellation();
				const bool usesTime = HE::matGlslUsesTime(mat->customShaderFragGlsl)
				                   || HE::matGlslUsesTime(mat->customShaderVertGlsl)
				                   || (tessHere && HE::matGlslUsesTime(mat->customShaderDispGlsl));
				st.previewTex = ctx.renderer->RenderMaterialPreview(*ctx.contentManager, st.materialId,
					(uint32_t)px, st.previewYaw, st.previewPitch, st.previewDist, st.previewShape,
					st.previewMeshId, previewClock);
				// A render that produced nothing (a shader that does not build) is
				// not worth retrying 60 times a second — the next edit asks again.
				st.previewAnimated = usesTime && st.previewTex != nullptr;
				if (swapped && mat)
				{
					mat->customShaderFragGlsl = std::move(origGlsl);
					mat->shaderParamData      = std::move(origData);
					mat->graphTexturePaths    = std::move(origTex);
					mat->graphLayerNames      = std::move(origLayers);
				}
				st.previewDirty  = false;
				s_lastPreviewMat = st.materialId;
			}
			// Material FUNCTIONS preview too: wrap the function in a lazily registered
			// scratch material (Output ← FunctionCall) and render that. The function's
			// codegen cache is invalidated on every committed edit, so the scratch
			// always reflects the current graph.
			else if (st.previewDirty && st.isFunction && ctx.renderer && ctx.contentManager &&
			         px >= 32)
			{
				bool hasOut = false;
				for (const auto& nn : st.graph.nodes)
					if (nn.type == MatNodeType::FnOutput) { hasOut = true; break; }
				if (hasOut && !st.relPath.empty())
				{
					if (st.fnPreviewMatId == HE::UUID{})
					{
						MaterialAsset scratch;
						scratch.type = HE::AssetType::Material;
						scratch.name = "__fnPreview_" + st.name;
						st.fnPreviewMatId = ctx.contentManager->registerMaterial(std::move(scratch));
					}
					HE::MaterialGraph pg;
					const int out  = pg.addNode(MatNodeType::Output);
					pg.findNode(out)->p[0] = 1.0f; // lit, so the function reads like a surface
					const int call = pg.addNode(MatNodeType::FunctionCall);
					pg.findNode(call)->s = st.relPath;
					pg.connect(call, 0, out, 0);   // first FnOutput → BaseColor
					// THIS function resolves to the canvas graph, not to the asset: a function
					// created in the Content Browser carries no graph until the first edit
					// saves one, so going through the asset previewed an empty function. Nested
					// FunctionCalls still resolve the normal way.
					HE::MatFunctionLoader loader = [&ctx, &st](const std::string& path)
					{
						return path == st.relPath ? &st.graph : loadFunctionGraph(ctx, path);
					};
					const HE::MatShaderGen gen = HE::generateFragment(pg, loader);
					if (MaterialAsset* sm = ctx.contentManager->getMaterialMutable(st.fnPreviewMatId))
					{
						sm->customShaderFragGlsl = gen.glsl;
						sm->shaderParamData.clear();
						for (const auto& slot : gen.params)
							sm->shaderParamData.insert(sm->shaderParamData.end(),
							                           slot.value, slot.value + 4);
						sm->graphTexturePaths = gen.textures;
						sm->graphLayerNames   = gen.layerNames;
						st.previewTex = ctx.renderer->RenderMaterialPreview(*ctx.contentManager,
							st.fnPreviewMatId, (uint32_t)px, st.previewYaw, st.previewPitch,
							st.previewDist, st.previewShape, st.previewMeshId, previewClock);
						st.previewAnimated = HE::matGlslUsesTime(gen.glsl) && st.previewTex != nullptr;
						// Consumed only where a render was actually ATTEMPTED — bailing out
						// above (no output pin yet, unsaved path) used to clear the flag too,
						// which left the preview blank until the next edit re-set it.
						st.previewDirty  = false;
						s_lastPreviewMat = st.materialId;
					}
				}
			}
			void* tex = st.previewTex;

			if (tex)
			{
				const bool flipY = (ctx.backend == HE::RendererBackend::OpenGL);
				const float side = (float)px;
				ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (av.x - side) * 0.5f);
				ImGui::Image(reinterpret_cast<ImTextureID>(tex), ImVec2(side, side),
					flipY ? ImVec2(0, 1) : ImVec2(0, 0),
					flipY ? ImVec2(1, 0) : ImVec2(1, 1));
			}
			else
				pdl->AddText(ImVec2(org.x + av.x * 0.5f - 28.0f, org.y + av.y * 0.5f - 6.0f),
					IM_COL32(150, 150, 150, 255), "(preview)");

			// A wired Displacement pin on a backend that does not tessellate: the
			// ball above is the flat mesh, and says so, rather than looking like a
			// graph whose height does nothing.
			if (tex && !st.isFunction && mat && !mat->customShaderDispGlsl.empty() &&
			    !(ctx.renderer && ctx.renderer->SupportsTessellation()))
			{
				char note[96];
				std::snprintf(note, sizeof(note), "Displacement not shown on %s",
				              backendLabel(ctx.backend));
				const ImVec2 ts = ImGui::CalcTextSize(note);
				const ImVec2 p0(org.x + 6.0f, org.y + av.y - ts.y - 10.0f);
				pdl->AddRectFilled(p0, ImVec2(p0.x + ts.x + 8.0f, p0.y + ts.y + 4.0f),
				                   IM_COL32(0, 0, 0, 150), 3.0f);
				pdl->AddText(ImVec2(p0.x + 4.0f, p0.y + 2.0f), EditorToolbar::kWarn, note);
			}

			// Orbit interaction over the whole preview area (an invisible button on top).
			ImGui::SetCursorScreenPos(org);
			// Right-drag orbits too — same muscle memory as the RMB-steered viewport.
			ImGui::InvisibleButton("##orbit", ImVec2(std::max(av.x, 1.0f), std::max(av.y, 1.0f)),
				ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
			// The preview sits inside the scrollable left column — claim the wheel
			// while the pointer is over it, or every zoom/orbit swipe ALSO scrolls
			// the column underneath.
			ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelY);
			ImGui::SetItemKeyOwner(ImGuiKey_MouseWheelX);
			if (ImGui::IsItemActive() &&
			    (ImGui::IsMouseDragging(ImGuiMouseButton_Left) || ImGui::IsMouseDragging(ImGuiMouseButton_Right)))
			{
				const ImVec2 md = ImGui::GetIO().MouseDelta;
				if (md.x != 0.0f || md.y != 0.0f)
				{
					st.previewYaw   -= md.x * 0.01f;
					st.previewPitch  = std::clamp(st.previewPitch + md.y * 0.01f, -1.45f, 1.45f);
					st.previewDirty  = true;
				}
			}
			// Scroll = zoom on every pointer device — a 3D orbit view zooms far
			// more often than it orbits, and taking the bare scroll away for a
			// swipe-orbit (tried once) just made zooming feel broken on a pad.
			// Orbiting is the drags above; 2D canvases are where swipe pans.
			if (ImGui::IsItemHovered() && ImGui::GetIO().MouseWheel != 0.0f)
			{
				st.previewDist  = std::clamp(st.previewDist - ImGui::GetIO().MouseWheel * 0.25f, 1.6f, 8.0f);
				st.previewDirty = true;
			}

			// ── Streaming overlay: REAL read progress for a picked mesh. ──────────
			// Only once the load has outlived a couple of frames — a small mesh lands
			// in one and a bar that flashes for 16 ms is noise, not information.
			if (!st.pendingMeshPath.empty() && ctx.contentManager &&
			    ImGui::GetTime() - st.pendingMeshStart > 0.15)
			{
				std::uint64_t rd = 0, total = 0;
				ctx.contentManager->asyncProgress(st.pendingMeshPath, rd, total);
				const float frac = total ? (float)((double)rd / (double)total) : 0.0f;
				pdl->AddRectFilled(org, ImVec2(org.x + av.x, org.y + av.y), IM_COL32(10, 12, 16, 175));
				const float pad = 14.0f, barH = 8.0f;
				const ImVec2 b0(org.x + pad, org.y + av.y * 0.5f - barH * 0.5f);
				const ImVec2 b1(org.x + av.x - pad, b0.y + barH);
				pdl->AddRectFilled(b0, b1, IM_COL32(38, 42, 52, 255), barH * 0.5f);
				if (frac > 0.0f)
					pdl->AddRectFilled(b0, ImVec2(b0.x + (b1.x - b0.x) * frac, b1.y),
					                   HE::Ed::Theme::u32(HE::Ed::Theme::AccentHi), barH * 0.5f);
				const std::string head = "Loading " + st.pendingMeshLabel;
				const std::string tail = total ? (formatBytes(rd) + " / " + formatBytes(total))
				                               : std::string("opening…");
				pdl->AddText(ImVec2(b0.x, b0.y - 22.0f), IM_COL32(226, 230, 238, 255), head.c_str());
				pdl->AddText(ImVec2(b0.x, b1.y + 8.0f),  IM_COL32(163, 156, 145, 255), tail.c_str());
			}
		}
		ImGui::EndChild();
		// Per-node preview indicator: shows WHICH node output the ball is displaying
		// (unlit) and offers the way back to previewing the whole material.
		if (st.previewNodeId != 0)
		{
			HE::Ed::Help::Scope helpScope("Material Preview");
			const MatGraphNode* pn = st.graph.findNode(st.previewNodeId);
			ImGui::TextColored(HE::Ed::Theme::TextHeading, "Previewing: %s",
				pn ? HE::matNodeDesc(pn->type).name : "?");
			ImGui::SameLine();
			if (EditorWidgets::smallButton("Show Material"))
			{ st.previewNodeId = 0; st.previewDirty = true; }
		}
		ImGui::Spacing();
		ImGui::TextDisabled(st.isFunction ? "Interface" : "Properties");
		ImGui::BeginChild("##matProps", ImVec2(0, 0), ImGuiChildFlags_Borders);
		{
			// Its own window, so it needs its own guard — the one above stops at
			// this child's border. The captions it prints are full phrases
			// ("Parameters (runtime-settable uniforms)") in a column narrower than
			// they are.
			EditorWidgets::WrapText wrapProps;

			if (st.isInstance)
				ImGui::TextDisabled("(instance — edit overrides on the right)");
			else if (!st.isFunction)
				panelEdit = drawParamConstPanel(st.graph);
			else
				// Functions: edit the interface (named, typed inputs/outputs) centrally.
				panelEdit = drawFunctionInterfacePanel(st.graph);
		}
		ImGui::EndChild();
	}
	ImGui::EndChild();
	ImGui::SameLine();

	// ── Right column: graph canvas OR generated shader code ──────────────────────
	ImGui::BeginChild("##matRight", ImVec2(0, 0), ImGuiChildFlags_Borders);
	const bool showGraph = !st.isInstance && (st.isFunction || st.viewMode == 0);
	if (st.isInstance && st.viewMode == 0)
	{
		// Instance tabs replace the canvas with the override panel; edits are applied
		// straight to the live asset (no graph → no regenerate/undo machinery here).
		// This branch is the only content of ##matRight that is prose — parameter
		// names, the "(checked = …)" note, the static-switch explanation — so the
		// wrap guard lives here rather than on the child: the other two branches are
		// the shader viewer (its own scrolling text box) and the node canvas, and
		// wrapping either would be wrong.
		EditorWidgets::WrapText wrap;
		if (mat && drawInstanceOverridePanel(ctx, st, *mat))
			st.previewDirty = true;
	}
	else if (!showGraph)
	{
		// Read-only generated fragment GLSL. The flag alone was already set, but
		// the box drew exactly like every editable field — same background, same
		// UI font — so it INVITED typing it would then swallow. Code font and a
		// sunken background say "viewer" before the first keystroke bounces.
		ImGui::TextDisabled("Generated fragment GLSL (read-only)");
		ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.07f, 0.07f, 0.075f, 1.0f));
		if (ctx.codeFont) ImGui::PushFont(ctx.codeFont);
		ImGui::InputTextMultiline("##shaderView", &st.lastGlsl, ImGui::GetContentRegionAvail(),
			ImGuiInputTextFlags_ReadOnly);
		if (ctx.codeFont) ImGui::PopFont();
		ImGui::PopStyleColor();
	}
	else
	{
	// Inline compile-error banner: the renderers fall back to magenta on a broken
	// shader — this SHOWS the compiler log instead of leaving the user guessing.
	if (!st.compileLog.empty())
	{
		ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.42f, 0.10f, 0.10f, 1.0f));
		ImGui::BeginChild("##shaderErr", ImVec2(0, 26), ImGuiChildFlags_None);
		ImGui::SetCursorPos(ImVec2(8, 5));
		ImGui::TextUnformatted("Shader compile error — hover for details");
		// A shader compiler's log is the worst case an auto-sized tooltip can be
		// handed: several lines, one of them quoting the offending source line and
		// hundreds of characters long. That single line decides the tooltip's
		// width, so the whole log ends up smeared across the display while the
		// short lines that actually name the error sit alone at the far left.
		// Wrapped at a fixed column it stays a block of text one can read.
		// IsWindowHovered rather than IsItemHovered because the banner's text is not
		// a hoverable item; it is still an exclusive gate — exactly one window is the
		// hovered one, and it reports false while a popup blocks it — so this tooltip
		// cannot be the second one submitted in a frame and APPEND into another.
		// BeginTooltip asked as a question, same contract as everywhere else.
		if (ImGui::IsWindowHovered())
		{
			if (ImGui::BeginTooltip())
			{
				{
					EditorWidgets::WrapText wrap(ImGui::GetFontSize() * 35.0f);
					ImGui::TextUnformatted(st.compileLog.c_str());
				}
				ImGui::EndTooltip();
			}
		}
		ImGui::EndChild();
		ImGui::PopStyleColor();
	}
	ImGui::BeginChild("##graphCanvas", ImGui::GetContentRegionAvail(), ImGuiChildFlags_None,
		ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove);
	// The node canvas is now the shared GraphEditor component (same frontend as the
	// HorizonCode graph). drawMaterialCanvas builds the Model adapter over st.graph and
	// maps every material-specific feature (comments, on-node params, per-node preview,
	// context menu, function open, clipboard, undo) onto its hooks, setting our edit flags.
	drawMaterialCanvas(st, ctx, assetOk, ImGui::GetContentRegionAvail(),
	                   structuralEdit, paramEdit, commentEdit, deleteNode);
	ImGui::EndChild(); // ##graphCanvas
	}                  // end graph-view branch

	ImGui::EndChild(); // ##matRight

	// Structural / committed edits (either column) → regenerate + push into the live material.
	if (deleteNode != 0) { st.graph.removeNode(deleteNode); structuralEdit = true; }
	if ((structuralEdit || paramEdit || panelEdit || commentEdit) && assetOk && !st.isInstance)
	{
		applyToMaterial(st, ctx);
		pushUndo(st);           // every committed edit becomes an undo step
		st.previewDirty = true; // material changed → refresh the preview
	}

	// Heavy-mesh confirmation for the preview picker — at window scope, since the
	// popup it was requested from is already closed.
	drawHeavyMeshConfirm(st, ctx);

	ImGui::End();
}
} // namespace MaterialEditorPanel
