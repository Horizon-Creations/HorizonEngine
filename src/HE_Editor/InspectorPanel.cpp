#include "InspectorPanel.h"
#include <cstdint>
#include "EditorApplication.h"           // AppContext, EditorUndo, panel plumbing
#include <Physics/CollisionLayers.h>     // the project's sixteen collision channels
#include "EditorWidgets.h"               // shared Content-Browser asset drop slot
#include "EditorHelp.h"                  // per-component scope for the property tooltips
#include "EditorTheme.h"                 // the accent for the "changed here" marker
#include "EditorMultiEdit.h"             // one edit, every selected entity
#include "HcEditorUtil.h"                // HorizonCode class listing (Script slot)
#include "TerrainTools.h"                // the Terrain section's Heightmap block
#include "LandscapeWorldTools.h"         // the Tile Landscape section
#include "StampHeightmap.h"              // "Edit Heightmap..." on a Landscape Stamp opens the Stamp Heightmap tab
#include "AutoLodDialog.h"               // Generate LODs on a foliage layer and a LOD component
#include "NotificationStore.h"          // the result line of Bake Impostor
#include "AudioMixView.h"                // the Audio Editor's bus dropdown (Audio Source, weather sounds)
#include <HorizonScene/HorizonScene.h>
#include <HorizonScene/Components/LandscapeWorldComponent.h> // not in HorizonScene.h: the Tile Landscape section
#include <HorizonScene/Components/LandscapeStampComponent.h>
#include <HorizonScene/CookedStatic.h>   // an entity under edit leaves the cooked block
#include <HorizonScene/EntityActive.h>   // the "Active" switch at the top of the panel
#include <HorizonScene/Components/NetworkComponent.h> // not in HorizonScene.h: the Network section
#include <HorizonScene/Components/MobilityComponent.h> // not in HorizonScene.h: the Mobility section
#include <HorizonScene/CookAnalysis.h>                    // the Mobility section's "why is it not cooked"
#include <HorizonScene/FoliagePaint.h>   // density-mask coverage + reset
#include <HorizonScene/LayerMeshPresets.h>   // the engine's layer meshes as ready-made settings
#include <HorizonScene/NavigationSystem.h>
#include <HorizonScene/ParticleSystem.h>
#include <HorizonScene/AnimationStateMachineSystem.h>
#include <Scripting/ScriptEngine.h>
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <ContentManager/DefaultAssets.h>   // kEngineCrossCardMeshId (foliage detail levels)
#include <Diagnostics/Log.h>
#include <MaterialGraph/MaterialGraph.h> // HE::MatParamKind for the entity param editor
#include <Types/Enums.h>
#include <glm/gtc/type_ptr.hpp>
#include <Diagnostics/Logger.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <HorizonScene/SplineCurve.h>      // the Spline section's length readout
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#ifdef HE_IMGUI_ENABLED
#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h> // InputText overloads for std::string
#endif

namespace InspectorPanel
{

#ifdef HE_IMGUI_ENABLED
// Every option in this panel is a labelled row (caption above a full-width
// control) and every explanatory line wraps to the panel — the Details dock is
// narrow and resizable, so a layout that depends on its width does not survive
// contact with it. Both live in EditorWidgets; these are the local spellings.
namespace Row = EditorWidgets::Row;
using EditorWidgets::hint;

// A collapsible group INSIDE a component (the Sky's "Sun & Moon", "Clouds" …).
// A bare tree node looked like one more row, so the groups did not read as
// groups. This is a framed bar like the component header but one step down:
// neutral instead of amber, a shorter bar, and its rows indented under it.
// Pair with ImGui::TreePop() when it returns true.
bool subSection(const char* label, bool defaultOpen)
{
	using namespace HE::Ed::Theme;
	ImGui::Spacing();
	ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0f, 3.0f));
	ImGui::PushStyleColor(ImGuiCol_Header,        warm(0.21f, 0.95f));
	ImGui::PushStyleColor(ImGuiCol_HeaderHovered, warm(0.27f, 0.95f));
	ImGui::PushStyleColor(ImGuiCol_HeaderActive,  warm(0.31f, 0.95f));
	const bool open = ImGui::TreeNodeEx(label, ImGuiTreeNodeFlags_Framed |
	                                           ImGuiTreeNodeFlags_SpanAvailWidth |
	                                           (defaultOpen ? ImGuiTreeNodeFlags_DefaultOpen : 0));
	ImGui::PopStyleColor(3);
	ImGui::PopStyleVar();
	return open;
}

// A scene is meant to hold at most one Sky and one Weather entity; everything in
// the engine reads the FIRST one it finds. A duplicate is therefore completely
// inert, and silently so — its sliders move and nothing in the viewport changes.
// Say it, right above the settings the user is about to waste time on.
void inertEnvironmentNote(bool isActive, const char* kind)
{
	if (isActive) return;
	ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.70f, 0.25f, 1.0f));
	ImGui::TextWrapped("This scene has more than one %s entity. Only one of them is "
	                   "used and it is not this one — these settings have no effect. "
	                   "Delete this entity in the Outliner.", kind);
	ImGui::PopStyleColor();
	ImGui::Separator();
}

// ─── Several entities selected ────────────────────────────────────────────────
// Count and names first, then the component sections every member has — the
// primary's rows, drawn through the very same renderFor(onlyComponent) the
// class tab uses, so a component that gains a field shows it here too. A
// component only SOME members carry is listed, greyed, rather than dropped
// silently: "why is Light missing" has an answer on screen.
//
// An edit in those rows lands on EVERY member, not just the primary. The rows
// themselves know nothing about that: the primary's component state is read
// before and after they run, the leaves that changed are written into the
// other members (EditorMultiEdit), all inside the one undo session the row
// already opened — so a single Ctrl+Z puts the whole selection back.

// Can a widget in this window change a value THIS frame? Serialising the
// primary's components twice a frame is cheap for an ordinary entity and not
// for a terrain, and neither is needed while the user merely looks at the
// panel. An edit needs input: a mouse button on or over the panel (the drag
// itself, a click on a combo, the release of an asset dropped from the Content
// Browser — that last one arrives with the source item still active and the
// panel not focused, hence the hover with AllowWhenBlockedByActiveItem), the
// wheel, or a key while the panel or one of its popups has the focus.
bool inputMayEditThisFrame()
{
	const ImGuiIO& io = ImGui::GetIO();
	const bool mouse = ImGui::IsMouseDown(ImGuiMouseButton_Left) ||
	                   ImGui::IsMouseReleased(ImGuiMouseButton_Left) ||
	                   ImGui::IsMouseClicked(ImGuiMouseButton_Left) ||
	                   io.MouseWheel != 0.0f;
	bool key = io.InputQueueCharacters.Size > 0;
	for (int k = ImGuiKey_NamedKey_BEGIN; !key && k < ImGuiKey_NamedKey_END; ++k)
		key = ImGui::IsKeyDown(static_cast<ImGuiKey>(k));
	if (!mouse && !key) return false;
	// RootAndChildWindows follows the popup hierarchy too, so a combo's list
	// or the asset picker opened from here still count as this panel.
	return ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) ||
	       ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows |
	                              ImGuiHoveredFlags_AllowWhenBlockedByActiveItem |
	                              ImGuiHoveredFlags_AllowWhenBlockedByPopup);
}

// Members an edit must NOT reach, and why:
//   - In a collab session, every member whose lock we do not hold. The editor
//     locks the primary alone (followSelection takes one subject), and
//     publishComponents sends nothing for an entity we do not own the lock
//     for — so a member edited locally would move on our screen and on nobody
//     else's, and one another participant holds would fight theirs on top.
//     Until there is a multi-lock model, a session means primary-only, and
//     the panel says so.
//   - A terrain, in or out of a session: its state is a quarter of a million
//     floats per capture, and a marquee around props near the origin picks
//     it up by its pivot. Nothing of a terrain's is right to copy anyway.
//     `skipTerrain` false leaves that rule out, for an edit that is not a
//     value copy (Add Component gives a terrain a fresh default component
//     like any other entity).
std::vector<Entity> membersToSkip(AppContext& ctx, const entt::registry& registry,
                                  const std::vector<Entity>& members, Entity primary,
                                  bool skipTerrain = true)
{
	std::vector<Entity> skip;
	const bool inSession = ctx.collab && ctx.collab->inSession();
	for (Entity e : members)
	{
		if (e == primary || !registry.valid(e)) continue;
		if (skipTerrain && registry.all_of<TerrainComponent>(e)) { skip.push_back(e); continue; }
		if (!inSession) continue;
		const auto subject = ctx.collab->subjectFor(
			static_cast<std::uint32_t>(entt::to_integral(e)));
		const HE::Net::LockInfo* lock = ctx.collab->lockFor(subject);
		if (!lock || lock->owner != ctx.collab->localParticipant())
			skip.push_back(e);
	}
	return skip;
}

// ── What the panel works out per SELECTION, not per frame ───────────────────
// The shared/partial component lists and the mixed leaves both walk every
// member — the lists through renderFor's collect mode, the mixed leaves
// through the serializer. Cheap for five entities, not for the thousand
// Ctrl+A now selects in a large level, every frame. So they are kept until the
// selection changes (its revision), until this panel changes something itself
// (`stale`), or until a short period runs out — what catches an edit made
// elsewhere (the gizmo, a script, a peer). Undo and scene loads replace the
// world, which clears the selection and bumps the revision anyway.
struct MultiSelectionCache
{
	const HorizonWorld* world    = nullptr;
	std::uint64_t       revision = ~0ull;
	int                 frame    = -100000;
	bool                stale    = true;
	std::vector<std::string>            common;    // on every member, primary's order
	std::vector<std::string>            partial;   // on the primary, not on every member
	std::vector<EditorMultiEdit::Mixed> mixed;
};
static MultiSelectionCache s_multi;

void refreshMultiSelection(AppContext& ctx, HorizonWorld& world, Entity primary,
                           const std::vector<Entity>& members)
{
	auto& registry = world.registry();
	MultiSelectionCache& c = s_multi;

	// Intersection of the component lists, in the primary's order.
	c.common.clear();
	c.partial.clear();
	InspectorPanel::listComponents(ctx, world, primary, c.common);
	for (Entity e : members)
	{
		if (e == primary) continue;
		std::vector<std::string> theirs;
		InspectorPanel::listComponents(ctx, world, e, theirs);
		for (auto it = c.common.begin(); it != c.common.end();)
		{
			if (std::find(theirs.begin(), theirs.end(), *it) != theirs.end()) { ++it; continue; }
			if (std::find(c.partial.begin(), c.partial.end(), *it) == c.partial.end())
				c.partial.push_back(*it);
			it = c.common.erase(it);
		}
	}

	// The mixed leaves: the primary's state against every other member's. A
	// terrain is left out on either side — its state is a quarter of a million
	// floats, and it never takes a copied value anyway (membersToSkip).
	c.mixed.clear();
	if (!registry.all_of<TerrainComponent>(primary))
	{
		std::vector<EditorMultiEdit::json> states;
		states.reserve(members.size());
		states.push_back(EditorMultiEdit::state(world, primary));
		for (Entity e : members)
		{
			if (e == primary || !registry.valid(e) || registry.all_of<TerrainComponent>(e)) continue;
			states.push_back(EditorMultiEdit::state(world, e));
		}
		c.mixed = EditorMultiEdit::mixed(states);
	}

	c.world    = &world;
	c.revision = ctx.selection.revision();
	c.frame    = ImGui::GetFrameCount();
	c.stale    = false;
}

void renderMultiSelection(AppContext& ctx, HorizonWorld& world, Entity primary)
{
	auto& registry = world.registry();
	const std::vector<Entity>& members = ctx.selection.entities();

	ImGui::Text("%zu entities selected", members.size());
	EditorWidgets::helpForKey("details.multi.count");
	{
		// The names, one line each; the primary is marked because it is the
		// one the fields below belong to. A Select All in a big level makes
		// this list thousands long, so past a screenful the rest is counted
		// rather than listed — the active one is always shown, last.
		constexpr std::size_t kNamesShown = 50;
		const bool cut = members.size() > kNamesShown;
		auto nameOf = [&](Entity e) {
			const auto* nc = registry.try_get<NameComponent>(e);
			return (nc && !nc->name.empty()) ? nc->name.c_str() : "(unnamed)";
		};
		ImGui::Indent();
		std::size_t listed = 0;
		for (Entity e : members)
		{
			if (cut && (e == primary || listed == kNamesShown - 1)) continue;
			if (e == primary) ImGui::BulletText("%s  (active)", nameOf(e));
			else              ImGui::BulletText("%s", nameOf(e));
			++listed;
		}
		if (cut)
		{
			ImGui::TextDisabled("\xe2\x80\xa6 and %zu more", members.size() - listed - 1);
			ImGui::BulletText("%s  (active)", nameOf(primary));
		}
		ImGui::Unindent();
	}
	ImGui::Separator();

	const int period = members.size() <= 256 ? 30 : 240;   // frames
	if (s_multi.stale || s_multi.world != &world ||
	    s_multi.revision != ctx.selection.revision() ||
	    ImGui::GetFrameCount() - s_multi.frame >= period)
		refreshMultiSelection(ctx, world, primary, members);
	const std::vector<std::string>& common  = s_multi.common;
	const std::vector<std::string>& partial = s_multi.partial;

	hint("Edits below apply to every selected entity that has the component; "
	     "the active entity's values are shown, and a field the selection "
	     "disagrees on says (mixed).");
	EditorWidgets::helpForKey("details.multi.shared");
	const std::vector<Entity> held = membersToSkip(ctx, registry, members, primary);
	if (ctx.collab && ctx.collab->inSession())
	{
		ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.70f, 0.25f, 1.0f));
		ImGui::TextWrapped("In a collaboration session only the entity you hold takes "
		                   "edits: %zu of the selected entities keep their values.",
		                   held.size());
		ImGui::PopStyleColor();
		EditorWidgets::helpForKey("details.multi.held");
	}
	ImGui::Separator();

	if (common.empty())
		ImGui::TextDisabled("(no component shared by all selected entities)");

	// The primary's state before the rows run, taken only on a frame an edit
	// can happen in. A terrain never propagates: its state is a quarter of a
	// million floats per capture, and there is no second entity it would be
	// right to copy a terrain's settings onto.
	const bool propagate = inputMayEditThisFrame() &&
	                       !registry.all_of<TerrainComponent>(primary);
	const EditorMultiEdit::json before =
		propagate ? EditorMultiEdit::state(world, primary) : EditorMultiEdit::json();

	// One renderFor per shared section. Each call capturePre()s on the mouse
	// press inside the window — a handful of whole-world captures on one frame,
	// which is the price of not duplicating the component editor.
	//
	// Around each, the fields the selection disagrees on: marked on the rows
	// whose label is the field's own name (Row::MixedScope), and all of them —
	// nested ones included — named in one line under the section.
	for (const std::string& label : common)
	{
		const char* key = InspectorPanel::componentKeyForLabel(label.c_str());
		bool structural = false;
		{
			const Row::MixedScope mixedRows(
				key ? EditorMultiEdit::rowMarks(s_multi.mixed, key)
				    : std::unordered_map<std::string, unsigned>{});
			structural = InspectorPanel::renderFor(ctx, world, primary, ctx.undoSys, label.c_str());
		}
		if (key)
		{
			const std::string differs = EditorMultiEdit::describe(s_multi.mixed, key);
			if (!differs.empty())
			{
				hint("Differs across the selection: %s", differs.c_str());
				EditorWidgets::helpForKey("details.multi.mixed");
			}
		}
		if (!structural) continue;
		s_multi.stale = true;
		// The header's "Remove Component" took the section off the primary
		// (with its own snapshotNow before the removal, which already holds
		// every member's state). The same removal on each member, WITHOUT an
		// undo of its own: one entry per member would turn the batch into N.
		std::vector<std::string> left;
		InspectorPanel::listComponents(ctx, world, primary, left);
		if (std::find(left.begin(), left.end(), label) != left.end()) continue;
		for (Entity e : members)
		{
			if (e == primary || !registry.valid(e)) continue;
			if (std::find(held.begin(), held.end(), e) != held.end()) continue;
			InspectorPanel::removeComponent(ctx, world, e, label.c_str(), nullptr);
		}
	}

	if (propagate && registry.valid(primary))
	{
		const auto changes = EditorMultiEdit::diff(before, EditorMultiEdit::state(world, primary));
		EditorMultiEdit::propagate(world, changes, members, primary, held);
		// The value just written is no longer mixed (except on a member that
		// could not take it) — the next frame has to say so, not the next period.
		if (!changes.empty()) s_multi.stale = true;
	}

	if (!partial.empty())
	{
		ImGui::Separator();
		ImGui::TextDisabled("Not on every selected entity:");
		EditorWidgets::helpForKey("details.multi.partial");
		ImGui::Indent();
		for (const std::string& label : partial)
			ImGui::TextDisabled("%s", label.c_str());
		ImGui::Unindent();
	}

	// ── Add Component, for all of them ───────────────────────────────────────
	// The single-entity button lives in renderFor, which draws it only for a
	// whole entity, never for one section — so a multi-selection had Remove on
	// every shared header and no way to add. The same menu over the whole
	// selection: it offers what any member lacks (the partial list above
	// included) and gives it to every member without it, under one snapshot.
	// In a session only what we hold takes it, like every other edit here.
	std::vector<Entity> targets;
	{
		const std::vector<Entity> skip =
			membersToSkip(ctx, registry, members, primary, /*skipTerrain=*/false);
		for (Entity e : members)
			if (std::find(skip.begin(), skip.end(), e) == skip.end()) targets.push_back(e);
	}
	ImGui::Spacing();
	ImGui::Separator();
	ImGui::Spacing();
	const float buttonW = 180.0f;
	ImGui::SetCursorPosX((ImGui::GetContentRegionAvail().x - buttonW) * 0.5f
	                     + ImGui::GetCursorPosX());
	if (ImGui::Button("Add Component", ImVec2(buttonW, 0)))
		ImGui::OpenPopup("##add_component_multi");
	EditorWidgets::helpForKey("details.multi.add-component");
	if (ImGui::BeginPopup("##add_component_multi"))
	{
		if (InspectorPanel::addComponentMenu(world, targets, ctx.undoSys)) s_multi.stale = true;
		ImGui::EndPopup();
	}
}
#endif

#ifdef HE_IMGUI_ENABLED
// An asset PATH of one type, combo-picked from the project's assets of that
// type: the Font of a UITextComponent, the Widget of a World Widget. For the
// font — the same list+selectable shape as the widget Font slot
// (UIEditorPanel.cpp's local assetSlot, for the "FontSize" elements). The
// field itself is a path string, like UIElement::font, not a UUID: step 2
// resolves it at runtime the same way widgets do (see
// docs/font-asset-survey-2026-10-29.md); whether it becomes a UUID is step 3's
// serialization decision, not this slot's.
static bool assetPathSlot(AppContext& ctx, const char* label, std::string& path, const char* idSuffix,
                          HE::AssetType type)
{
	const bool inlineSlot = Row::labelCell(label);
	if (!inlineSlot)
	{
		ImGui::TextUnformatted(label);
		ImGui::SameLine();
	}
	const std::string shown = path.empty()
		? "(none)" : std::filesystem::path(path).stem().string();
	ImGui::SetNextItemWidth(inlineSlot ? ImGui::GetContentRegionAvail().x : -FLT_MIN);
	bool changed = false;
	if (ImGui::BeginCombo((std::string("##fontslot_") + idSuffix).c_str(), shown.c_str()))
	{
		if (ImGui::Selectable("(none)", path.empty()) && !path.empty())
		{
			path.clear();
			changed = true;
		}
		for (const auto& a : HcEditorUtil::listAssets(ctx.contentManager, type))
		{
			if (ImGui::Selectable((a.label + "##" + a.path).c_str(), path == a.path))
			{
				path    = a.path;
				changed = true;
			}
		}
		ImGui::EndCombo();
	}
	// Same reasoning as the widget Font slot's tooltip: the combo shows only the
	// file stem, and the content-relative path is what the hover is for.
	if (ImGui::IsItemHovered() && !path.empty())
	{
		ImGui::BeginTooltip();
		{
			EditorWidgets::WrapText wrap(ImGui::GetFontSize() * 35.0f);
			ImGui::TextUnformatted(path.c_str());
		}
		ImGui::EndTooltip();
	}
	if (const EditorWidgets::AssetDrop drop = EditorWidgets::acceptAssetDrop(ctx, HE::AssetType::Font, "font"))
	{
		path    = drop.relPath;
		changed = true;
	}
	return changed;
}
#endif

// ─── Inspector (Details panel) ────────────────────────────────────────────────
void render(AppContext& ctx)
{
#ifdef HE_IMGUI_ENABLED
	if (ctx.fontHeading) ImGui::PushFont(ctx.fontHeading);
	ImGui::Begin("Details");
	if (ctx.fontHeading) ImGui::PopFont();

	const Entity primary = ctx.selection.primary();
	if (!ctx.world || primary == entt::null ||
	    !ctx.world->registry().valid(primary))
	{
		ImGui::TextDisabled("(no entity selected)");
		ImGui::End();
		return;
	}

	// ── More than one entity: the fields they have in common ─────────────────
	// The header says how many and which; below it, every component section
	// that EVERY member carries, in the primary's order. The rows show the
	// primary's values and an edit lands on all of them (see
	// renderMultiSelection for how, without a second component editor).
	if (ctx.selection.size() > 1)
	{
		renderMultiSelection(ctx, *ctx.world, primary);
		ImGui::End();
		return;
	}

	// ── Collaboration: is someone else editing this? ─────────────────────────
	// Shown before any field, because the useful moment is *before* the user
	// starts typing into something their change would fight over.
	if (ctx.collab && ctx.collab->inSession())
	{
		const auto subject = ctx.collab->subjectFor(
			static_cast<std::uint32_t>(entt::to_integral(primary)));
		if (const HE::Net::LockInfo* lock = ctx.collab->lockFor(subject);
		    lock && lock->owner != ctx.collab->localParticipant())
		{
			float rgb[3];
			ctx.collab->colorFor(lock->owner, rgb);
			ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(rgb[0], rgb[1], rgb[2], 1.0f));
			ImGui::TextWrapped("%s is editing this entity — your changes would "
			                   "collide with theirs.",
			                   lock->ownerName.empty() ? "Someone else"
			                                           : lock->ownerName.c_str());
			ImGui::PopStyleColor();
			ImGui::Separator();
		}
	}

	InspectorPanel::renderFor(ctx, *ctx.world, primary, ctx.undoSys);

	ImGui::End();
#else
	(void)ctx;
#endif // HE_IMGUI_ENABLED
}

#ifdef HE_IMGUI_ENABLED
// "x = coverage (share of …), y = strength (0..1), …" → "coverage", "strength":
// the component names a material graph's tooltip spells out, at most two words,
// a trailing "of"/"per"/"in" dropped. Empty where the tooltip names none.
static std::string componentName(const std::string& tip, char axis)
{
	const std::string key = std::string(1, axis) + " = ";
	size_t at = 0;
	while ((at = tip.find(key, at)) != std::string::npos)
	{
		if (at == 0 || tip[at - 1] == ' ' || tip[at - 1] == '(') break;
		at += key.size();
	}
	if (at == std::string::npos) return {};
	at += key.size();
	const size_t end = tip.find_first_of("(,.:;", at);
	std::string words[2];
	int n = 0;
	size_t p = at;
	while (n < 2 && p < end && p < tip.size())
	{
		while (p < end && tip[p] == ' ') ++p;
		const size_t q = std::min(end, tip.find(' ', p));
		if (q > p) words[n++] = tip.substr(p, q - p);
		p = q;
	}
	if (n == 2 && (words[1] == "of" || words[1] == "per" || words[1] == "in" || words[1] == "as"))
		n = 1;
	return n == 2 ? words[0] + " " + words[1] : n == 1 ? words[0] : std::string();
}

// Small captions under the fields of the vector row just drawn, one per field.
static void componentCaptions(const std::string& tip, int count)
{
	std::string names[4];
	bool any = false;
	for (int k = 0; k < count; ++k) { names[k] = componentName(tip, "xyzw"[k]); any |= !names[k].empty(); }
	if (!any) return;
	const ImVec2 mn = ImGui::GetItemRectMin(), mx = ImGui::GetItemRectMax();
	const float  inner = ImGui::GetStyle().ItemInnerSpacing.x;
	const float  fw    = (mx.x - mn.x - inner * (count - 1)) / static_cast<float>(count);
	const float  size  = ImGui::GetFontSize() * 0.8f;
	const float  y     = ImGui::GetCursorScreenPos().y - ImGui::GetStyle().ItemSpacing.y * 0.5f;
	ImDrawList*  dl    = ImGui::GetWindowDrawList();
	const ImU32  col   = ImGui::GetColorU32(ImGuiCol_TextDisabled);
	auto measure = [&](const std::string& s) { return ImGui::GetFont()->CalcTextSizeA(size, FLT_MAX, 0.0f, s.c_str()); };
	for (int k = 0; k < count; ++k)
	{
		if (names[k].empty()) continue;
		const float  x0 = mn.x + k * (fw + inner);
		// A caption wider than its field ends in "..." rather than being cut
		// mid-word ("direction offs").
		if (measure(names[k]).x > fw)
		{
			while (!names[k].empty() && measure(names[k] + "...").x > fw) names[k].pop_back();
			names[k] += "...";
		}
		const ImVec2 ts = measure(names[k]);
		dl->PushClipRect(ImVec2(x0, y), ImVec2(x0 + fw, y + size + 2.0f), true);
		dl->AddText(ImGui::GetFont(), size, ImVec2(x0 + std::max(0.0f, (fw - ts.x) * 0.5f), y), col, names[k].c_str());
		dl->PopClipRect();
	}
	ImGui::Dummy(ImVec2(0.0f, size - ImGui::GetStyle().ItemSpacing.y * 0.5f));
}

// How many of a vector parameter's fields to show: trailing ones the tooltip
// calls "reserved" are padding in the shader's layout, not something to edit.
static int visibleComponents(const std::string* tip, int count)
{
	while (tip && count > 1 && componentName(*tip, "xyzw"[count - 1]) == "reserved") --count;
	return count;
}

// A material parameter's vector: plain fields. Row::dragFloat2/4 paint the
// X/Y/Z axis colours, which say "position" about numbers that are not one.
static bool paramDragN(const char* label, float* v, int n)
{
	ImGui::PushID(label);
	if (!EditorWidgets::Row::labelCell(label)) ImGui::TextUnformatted(label);
	EditorWidgets::helpForLabel(label);
	ImGui::SetNextItemWidth(-FLT_MIN);
	const bool changed = ImGui::DragScalarN("##v", ImGuiDataType_Float, v, n, 0.01f, nullptr, nullptr, "%.2f");
	ImGui::PopID();
	return changed;
}

// The project's sixteen collision-channel names, as a combo's item list.
//
// The names come from the PROJECT (Project Settings ▸ Physics ▸ Collision Layers) and
// are data, not literals — which is why the combo below asks for its help by key
// rather than by label. Without a project open the default names stand, so the
// row still reads "Default"/"Player"/… instead of sixteen blanks.
struct CollisionLayerNames
{
	std::string names[HE::CollisionLayerConfig::kCount];
	const char* items[HE::CollisionLayerConfig::kCount] = {};

	explicit CollisionLayerNames(AppContext& ctx)
	{
		static const HE::CollisionLayerConfig kFallback;
		const HE::CollisionLayerConfig& cfg =
			ctx.projectManager ? ctx.projectManager->currentProject().collisionLayers : kFallback;
		for (int i = 0; i < HE::CollisionLayerConfig::kCount; ++i)
		{
			names[i] = cfg.layerName(i);
			items[i] = names[i].c_str();
		}
	}
};

// The mixer bus a component plays through: the Audio Editor's dropdown (the
// project's buses, a bus that is gone shown as missing) rather than free text,
// where a typo was a silent route to Master. Returns true when another bus was
// picked; the caller takes the undo snapshot, a combo pick is not something
// trackEdit sees.
bool busRow(AppContext& ctx, const char* label, std::string& bus)
{
	const HE::AudioBusConfig* buses =
		(ctx.projectManager && !ctx.projectManager->currentProject().path.empty())
			? &ctx.projectManager->currentProject().audioBuses : nullptr;
	ImGui::PushID(label);
	if (!EditorWidgets::Row::labelCell(label))
		ImGui::TextUnformatted(label, std::strstr(label, "##"));
	ImGui::SetNextItemWidth(-FLT_MIN);
	const bool changed = HE::Ed::AudioMix::drawBusCombo(buses, bus, true, "The Clip's Bus");
	// This component's entry, not the Audio Editor's the combo asked for.
	EditorWidgets::helpForLabel(label);
	ImGui::PopID();
	return changed;
}

// One combo for both components that carry a channel. The value is a uint8_t
// that nothing on the way in validates, so it is clamped FOR THE WIDGET only and
// never written back — the same rule the Collider's Shape row follows and for
// the same reason: repairing a component from a draw call is a scene edit nobody
// asked for, that no undo step covers and that would not even mark the scene
// dirty. Returns true when the author picked a different channel.
bool collisionLayerRow(const char* label, uint8_t* value,
                       const CollisionLayerNames& layers, EditorUndo* undo)
{
	constexpr int kCount = HE::CollisionLayerConfig::kCount;
	const int  raw     = static_cast<int>(*value);
	const bool unknown = raw >= kCount;
	int        shown   = unknown ? 0 : raw;
	bool       changed = false;
	// Row::combo asks for its own tooltip under the open component scope, so the
	// entry this resolves to is "Rigid Body/Collision Layer" or "Character
	// Controller/Collision Layer" depending on which section is drawing.
	if (EditorWidgets::Row::combo(label, &shown, layers.items, kCount))
	{
		if (undo) undo->snapshotNow();
		*value  = static_cast<uint8_t>(shown);
		changed = true;
	}
	if (unknown && static_cast<int>(*value) == raw)
		hint("This entity's collision layer (%d) is past the sixteen this project has, "
		     "so physics puts the body on Default and the row above shows Default. "
		     "Pick any other layer to store a real value in the scene.", raw);
	return changed;
}

// ── Placed prefabs ───────────────────────────────────────────────────────────
// What the Details panel says about an entity that belongs to a placed prefab:
// which asset, which overrides were authored here (and a way to take each one
// back), and the way into the asset. The override list is the instance's own
// (PrefabInstanceComponent), filled by EditorApplication::recordPrefabEdits
// after every edit; this panel only shows and drains it.
//
// Overrides are named the way the scene format spells them ("light /
// intensity"), not the way the rows above are labelled ("Light ▸ Brightness"):
// the list is the serializer's diff, and the serializer knows nothing about
// labels. The component headers below get a marker, which is where the two
// meet — through the small table right here, the one place a label is tied to
// a scene-format key.

// The placements this entity belongs to, resolved once per draw: the roots
// that bind it, and for each the template key it answers to there.
struct PrefabMembership
{
	struct Of { Entity root; HE::UUID templateKey; };
	std::vector<Of> instances;
	// An entity no placement binds, sitting under one: added here. The nearest
	// enclosing placement's root, so the section can say which one and offer
	// to take the addition back. Null for a bound entity or a plain one.
	Entity addedUnder = entt::null;
	bool any() const { return !instances.empty() || addedUnder != entt::null; }

	// Every override on this entity's record of a component, across the
	// placements that bind it — what the header marker lists.
	std::vector<std::string> overriddenProperties(entt::registry& registry, const char* key) const
	{
		std::vector<std::string> out;
		for (const Of& of : instances)
		{
			const auto* inst = registry.try_get<PrefabInstanceComponent>(of.root);
			if (!inst) continue;
			for (const auto& o : inst->overrides)
				if (o.templateEntity == of.templateKey && o.component == key)
					out.push_back(o.property.empty() ? std::string("(whole component)") : o.property);
		}
		return out;
	}
};

PrefabMembership prefabMembershipOf(HorizonWorld& world, Entity entity)
{
	PrefabMembership m;
	auto& registry = world.registry();
	const auto* idc = registry.try_get<EntityIdComponent>(entity);
	if (!idc) return m;
	for (Entity root : SceneSerializer::prefabInstancesBinding(world, entity))
		m.instances.push_back({ root, registry.get<PrefabInstanceComponent>(root).templateOf(idc->id) });
	if (m.instances.empty())
	{
		const auto* h = registry.try_get<HierarchyComponent>(entity);
		for (Entity up = h ? h->parent : entt::null; up != entt::null && registry.valid(up);)
		{
			if (registry.all_of<PrefabInstanceComponent>(up)) { m.addedUnder = up; break; }
			const auto* uh = registry.try_get<HierarchyComponent>(up);
			up = uh ? uh->parent : entt::null;
		}
	}
	return m;
}

// The asset's records, parsed once per asset payload rather than once per
// frame: the structure rows below need record names, and the blob of a prefab
// that holds a terrain is megabytes. Re-read when the payload moved (a push,
// a reload) or the undo revision changed (anything else that could have
// swapped the resident copy went through a snapshot).
const SceneSerializer::PrefabRecordIndex& prefabRecordIndexFor(const PrefabAsset& asset, uint64_t revision)
{
	static HE::UUID                          s_asset;
	static const uint8_t*                    s_data     = nullptr;
	static size_t                            s_size     = 0;
	static uint64_t                          s_revision = ~uint64_t(0);
	static SceneSerializer::PrefabRecordIndex s_index;
	if (s_asset != asset.id || s_data != asset.data.data() || s_size != asset.data.size() ||
	    s_revision != revision)
	{
		s_asset    = asset.id;
		s_data     = asset.data.data();
		s_size     = asset.data.size();
		s_revision = revision;
		s_index    = SceneSerializer::indexPrefabRecords(asset.data);
	}
	return s_index;
}

// The "Prefab Instance" section, one block per placement that binds the
// entity (two for the root of a nested instance).
void prefabInstanceSection(AppContext& ctx, HorizonWorld& world, Entity entity,
                           const PrefabMembership& membership, uint64_t revision)
{
	auto& registry = world.registry();
	HE::Ed::Help::Scope scope("Prefab Instance");

	// ── Added here ───────────────────────────────────────────────────────────
	// Not part of the prefab: the placement's sync never touches it, a push
	// writes it into the asset as a new record. The one thing to offer is the
	// way back out, and the root, where the rest of the placement's changes are.
	if (membership.addedUnder != entt::null)
	{
		const Entity root = membership.addedUnder;
		ImGui::PushID(static_cast<int>(entt::to_integral(root)));
		const bool open = ImGui::CollapsingHeader("Prefab Instance", ImGuiTreeNodeFlags_DefaultOpen);
		EditorWidgets::helpForKey("details.prefab");
		if (open)
		{
			EditorWidgets::WrapText wrap;
			const auto* rn = registry.try_get<NameComponent>(root);
			ImGui::Text("Added here, under %s", rn ? rn->name.c_str() : "(unnamed)");
			ImGui::TextDisabled("Not part of the prefab: changes to the prefab do not reach it, and "
			                    "Push to Prefab would write it into the asset.");
			if (EditorWidgets::smallButton("Select Root")) ctx.selection.set(root);
			ImGui::SameLine();
			ImGui::BeginDisabled(ctx.isPlaying || !ctx.revertPrefabAddition);
			if (EditorWidgets::smallButton("Remove Addition"))
				ctx.revertPrefabAddition(root, entity);
			ImGui::EndDisabled();
		}
		ImGui::PopID();
		ImGui::Separator();
		return;
	}

	for (const PrefabMembership::Of& of : membership.instances)
	{
		auto* inst = registry.try_get<PrefabInstanceComponent>(of.root);
		if (!inst) continue;
		ImGui::PushID(static_cast<int>(entt::to_integral(of.root)));
		const bool open = ImGui::CollapsingHeader("Prefab Instance", ImGuiTreeNodeFlags_DefaultOpen);
		EditorWidgets::helpForKey("details.prefab");
		if (open)
		{
			EditorWidgets::WrapText wrap;

			// Which asset. Resident or not — a placement whose asset is gone
			// still says what it was placed from.
			const PrefabAsset* asset = ctx.contentManager ? ctx.contentManager->getPrefab(inst->asset) : nullptr;
			if (asset)
			{
				ImGui::Text("Instance of %s", asset->name.empty() ? "(unnamed prefab)" : asset->name.c_str());
				if (!asset->path.empty()) ImGui::TextDisabled("%s", asset->path.c_str());
			}
			else
				ImGui::TextDisabled("Instance of a prefab that is not loaded.");

			// A child says which placement it is part of, and offers the root —
			// that is where the whole instance's list and the push button are.
			const bool isRoot = (of.root == entity);
			if (!isRoot)
			{
				const auto* rn = registry.try_get<NameComponent>(of.root);
				ImGui::Text("Part of %s", rn ? rn->name.c_str() : "(unnamed)");
				ImGui::SameLine();
				if (EditorWidgets::smallButton("Select Root"))
					ctx.selection.set(of.root);
			}

			// The list, COPIED before any button below rewrites it: a revert
			// syncs the placement, and a sync may emplace components — the
			// component pointer above is not to be read after that.
			const std::vector<PrefabInstanceComponent::Override> all = inst->overrides;
			inst = nullptr;
			// The overrides on THIS entity's record.
			std::vector<PrefabInstanceComponent::Override> mine;
			for (const auto& o : all)
				if (o.templateEntity == of.templateKey) mine.push_back(o);
			if (mine.empty())
				ImGui::TextDisabled(isRoot ? "Nothing on the root was changed here."
				                           : "Nothing on this entity was changed here.");
			else
			{
				EditorWidgets::subHeading("Changed here");
				int i = 0;
				for (const auto& o : mine)
				{
					ImGui::PushID(i++);
					if (o.component == "__name")
						ImGui::BulletText("name");
					else if (o.property.empty())
						ImGui::BulletText("%s (whole component)", o.component.c_str());
					else
						ImGui::BulletText("%s / %s", o.component.c_str(), o.property.c_str());
					ImGui::SameLine();
					const bool revert = EditorWidgets::smallButton("Revert");
					ImGui::PopID();
					if (revert && ctx.revertPrefabOverride)
					{
						ctx.revertPrefabOverride(of.root, o);
						break; // the list this loop walks was just rewritten
					}
				}
			}

			// ── Structure: children deleted here, children added here ────
			// Not in the override list (the world says them — a dead binding,
			// an unbound entity), listed on the root, where the placement is.
			// The removed rows need the asset for the record names; the added
			// rows do not.
			SceneSerializer::PrefabStructure structure;
			if (isRoot)
			{
				if (asset)
					structure = SceneSerializer::prefabStructureOf(
						world, of.root, prefabRecordIndexFor(*asset, revision));
				else
					structure = SceneSerializer::prefabStructureOf(
						world, of.root, SceneSerializer::PrefabRecordIndex{});
				if (structure.any()) EditorWidgets::subHeading("Structure changed here");
				int i = 0;
				bool acted = false;
				for (const auto& r : structure.removedHere)
				{
					ImGui::PushID(1000 + i++);
					ImGui::BulletText("%s (removed here)", r.name.c_str());
					ImGui::SameLine();
					ImGui::BeginDisabled(ctx.isPlaying || !ctx.revertPrefabRemoval);
					const bool revert = EditorWidgets::smallButton("Restore");
					ImGui::EndDisabled();
					ImGui::PopID();
					if (revert && ctx.revertPrefabRemoval && !acted)
					{
						ctx.revertPrefabRemoval(of.root, r.templateEntity);
						acted = true;   // the sync just rewrote the table; keep drawing, act once
					}
				}
				for (Entity added : structure.addedHere)
				{
					ImGui::PushID(1000 + i++);
					const auto* an = registry.try_get<NameComponent>(added);
					ImGui::BulletText("%s (added here)", an ? an->name.c_str() : "(unnamed)");
					ImGui::SameLine();
					if (EditorWidgets::smallButton("Select")) ctx.selection.set(added);
					ImGui::SameLine();
					ImGui::BeginDisabled(ctx.isPlaying || !ctx.revertPrefabAddition);
					const bool revert = EditorWidgets::smallButton("Remove Addition");
					ImGui::EndDisabled();
					ImGui::PopID();
					if (revert && ctx.revertPrefabAddition && !acted)
					{
						ctx.revertPrefabAddition(of.root, added);
						acted = true;
					}
				}
			}

			// The whole placement: how much of it is authored here, and the
			// way back into the asset. On the root, because that is the
			// instance; a child shows the count so the number is not a
			// surprise on the way up.
			const size_t total = all.size() + structure.removedHere.size() + structure.addedHere.size();
			if (isRoot)
			{
				if (total > mine.size())
					ImGui::TextDisabled("%zu change(s) on this instance, %zu of them on children "
					                    "or the structure.", total, total - mine.size());
				const bool canRevert = asset && !ctx.isPlaying && ctx.revertPrefabOverride;
				const bool canWrite  = asset && !ctx.isPlaying && ctx.pushToPrefab;
				ImGui::BeginDisabled(!canRevert || total == 0);
				if (EditorWidgets::button("Revert All"))
				{
					// One at a time through the same path as the row buttons —
					// each is its own undo step, which is also how they were made.
					// Structure first: an override on a child that is about to
					// be removed would otherwise be reverted for nothing, and a
					// restored child comes back as the asset has it.
					if (ctx.revertPrefabAddition)
						for (Entity added : structure.addedHere) ctx.revertPrefabAddition(of.root, added);
					if (ctx.revertPrefabRemoval)
						for (const auto& r : structure.removedHere) ctx.revertPrefabRemoval(of.root, r.templateEntity);
					for (const auto& o : all) ctx.revertPrefabOverride(of.root, o);
				}
				ImGui::EndDisabled();
				ImGui::SameLine();
				ImGui::BeginDisabled(!canWrite);
				if (EditorWidgets::button("Push to Prefab"))
					ImGui::OpenPopup("Push to Prefab?");
				ImGui::EndDisabled();
				if (!canWrite && ctx.isPlaying)
					hint("Not while playing — play runs on a copy of the world.");
				else if (!asset)
					hint("The prefab asset is not loaded, so there is nothing to write to.");

				EditorWidgets::pinDialogToEditorWindow(ImVec2(380.0f, 0.0f));
				if (ImGui::BeginPopupModal("Push to Prefab?", nullptr,
				                           ImGuiWindowFlags_AlwaysAutoResize))
				{
					{
						EditorWidgets::WrapText wrapDialog;
						ImGui::TextUnformatted("Write this placement into the prefab asset?");
						if (asset && !asset->path.empty()) ImGui::TextDisabled("%s", asset->path.c_str());
						ImGui::Spacing();
						ImGui::TextUnformatted("Every placement of it, in every scene, takes these "
						                       "values the next time it is synced. What other "
						                       "placements changed for themselves stays as it is. "
						                       "A child deleted here leaves them too; one added "
						                       "here reaches them.");
						ImGui::Spacing();
						ImGui::TextDisabled("Undo takes this scene back, not the prefab file: the "
						                    "next save syncs the placements against what was pushed.");
						ImGui::Spacing();
					}
					if (EditorWidgets::primaryButton("Push"))
					{
						if (ctx.pushToPrefab) ctx.pushToPrefab(of.root);
						ImGui::CloseCurrentPopup();
					}
					ImGui::SameLine();
					if (EditorWidgets::button("Cancel")) ImGui::CloseCurrentPopup();
					ImGui::EndPopup();
				}
			}
			else
			{
				// A child does not compute the structure (that is the root's
				// row); it says how many value changes the placement holds.
				if (total > mine.size())
					ImGui::TextDisabled("%zu change(s) on the whole instance.", total);
			}
		}
		ImGui::PopID();
	}
	ImGui::Separator();
}
#endif // HE_IMGUI_ENABLED

// The body of the Details panel: every component's rows, drawn against an
// EXPLICIT world + entity instead of the editor's current selection. Split out
// so a panel editing a template subtree in its OWN scratch world — the
// HorizonCode class tab's component list — gets this exact component editor
// rather than a second copy of it that would drift the first time a component
// gained a field.
//
// `undo` is the editor's SCENE undo system, or null. A scratch world passes
// null: capturePre() serializes the whole scene, which is not what is being
// edited there, and every use of it below is already null-guarded.
//
// Two extra modes, both driven through the one `componentHeader` gate below so
// they can never disagree with what this function actually draws:
//   `only`    — draw ONLY the section with that label (the class tab's component
//               tree selects a single component and expects just its fields).
//   `collect` — draw NOTHING, and report the labels of the sections this entity
//               would have. That is where the class tab's tree rows come from:
//               a hand-written second list of component names would drift the
//               first time a component was added here.
//   `removeMatching` — draw nothing and REMOVE the component `only` names, by
//               taking the same path the header's right-click menu takes. A
//               label→type map for removal would be a third list to keep in
//               step; this way there is still only the one.
// In the two silent modes this function must emit no ImGui calls at all — it
// runs while the caller's tree child window is the current one.
// Returns whether a component was ADDED or REMOVED — a caller tracking unsaved
// changes cannot see either from the outside (the add menu lives in a popup,
// which is its own ImGui window, and a removal happens on a click that leaves
// no active item behind).
bool renderForImpl(AppContext& ctx, HorizonWorld& world, Entity entity, EditorUndo* undo,
                   const char* only, std::vector<std::string>* collect,
                   bool removeMatching = false)
{
#ifdef HE_IMGUI_ENABLED
	auto& registry = world.registry();
	const bool quiet = (collect != nullptr) || removeMatching;
	bool structuralChange = false;

	// The controls below write the entity's fields raw (mesh, material, shadows), which nothing
	// can observe. An entity in front of the inspector is being edited: it leaves the cooked block
	// (a no-op unless cooking is on) and is walked like any entity, this frame's edit included.
	HE::uncookEntity(registry, entity);

	// Which placed prefabs this entity belongs to — drawn as a section under
	// the name and as a marker on every component header that has an override.
	// Only for the real scene: a scratch world (null undo) has no placements.
	const PrefabMembership membership =
		(!quiet && !only && undo) ? prefabMembershipOf(world, entity) : PrefabMembership{};

	// The slot componentHeader renames as it walks the components. It exists for
	// the whole call, so an early return out of any section still unwinds it and
	// no later panel inherits "Rigid Body" as its tooltip scope.
	HE::Ed::Help::Scope helpScope("");
	// The Details panel's layout: names in a column on the left, controls in
	// the column to its right (Row::InlineLabels), and a tighter row pitch than
	// the editor-wide theme — this panel is the longest list in the editor, and
	// at the theme's padding a property cost 40 px. Popups opened from here
	// (the component menu, the asset picker) are separate windows but share the
	// style stack, so they are compact as well, which suits them.
	EditorWidgets::Row::InlineLabels labelColumn;
	// Not in the silent modes: listComponents promises to emit no ImGui calls.
	if (!quiet)
	{
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0f, 3.0f));
		ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,  ImVec2(8.0f, 4.0f));
	}
	struct PopStyle
	{
		bool on;
		~PopStyle() { if (on) ImGui::PopStyleVar(2); }
	} popStyle{ !quiet };
	// The same slot for the undo history: every entry a component section
	// pushes is labelled with that component ("Light", "Rigid Body") — set by
	// componentHeader alongside the help scope — and unwound here so no later
	// panel inherits the last component drawn.
	EditorUndo::Context undoScope(undo, "Details");

	// Pre-frame world state for undo. capturePre() serializes the WHOLE world, so it
	// must NOT run every frame — doing so dropped the editor to ~15 ms the instant any
	// entity was selected (the terrain's sculptHeights alone is 263k floats). An edit
	// can only START on a mouse press inside this panel, so capture the pre-state only
	// then; the widget's IsItemActivated (same frame) stashes it.
	if (undo && !quiet
	    && ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows)
	    && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
		undo->capturePre();
	auto trackEdit = [&]
	{
		if (!undo) return;
		if (ImGui::IsItemActivated())            undo->stashPre();
		if (ImGui::IsItemDeactivatedAfterEdit()) undo->commitPending();
	};
	// What the undo history calls the removal a section is about to do
	// ("Remove Light"): set by componentHeader, which knows the label, and read
	// by the section's own `if (removed) …` line, which does not.
	std::string removeLabel;

	// Header with a right-click "Remove Component" menu. Returns true when
	// the section is open; sets `removed` when the user removed the component.
	// The single gate every component section passes through — which is what
	// makes the `only` filter and the `collect` listing complete by
	// construction rather than by maintenance.
	auto componentHeader = [&](const char* label, bool removable, bool& removed) -> bool
	{
		removed = false;
		// Also the one place that knows which component's rows come next, which
		// is what every property tooltip below is looked up under ("Light/Range"
		// rather than a bare "Range" that four components would answer to). Set
		// before the early returns so the silent modes leave it alone.
		HE::Ed::Help::setScope(label);
		if (undo) undo->setContext(label);
		if (collect) { collect->push_back(label); return false; }
		if (only && std::strcmp(only, label) != 0) return false;
		// Removal mode: report it as removed and draw nothing — the section's
		// own `if (removed) registry.remove<T>(entity)` does the rest.
		removeLabel = std::string("Remove ") + label;
		if (removeMatching) { removed = removable; structuralChange = removable; return false; }
		// The one look every component header has: a taller bar than the rows
		// under it, the heading colour, and a gap above so the sections read
		// as blocks rather than one long list.
		ImGui::Spacing();
		ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0f, 5.0f));
		ImGui::PushStyleColor(ImGuiCol_Text, HE::Ed::Theme::TextHeading);
		const bool open = ImGui::CollapsingHeader(label, ImGuiTreeNodeFlags_DefaultOpen);
		ImGui::PopStyleColor();
		ImGui::PopStyleVar();
		// What the component IS, on the header itself — the question that comes
		// before any of its properties.
		{
			char key[96];
			std::snprintf(key, sizeof(key), "Component/%s", label);
			EditorWidgets::helpForKey(key);
		}
		// Right-click: the component as a whole. Copy needs nothing but the
		// scene key; Paste and Reset WRITE the component, so each takes an undo
		// snapshot of its own — a popup is its own ImGui window, and the panel's
		// press-to-capture above never saw the click that landed here. Both also
		// report as a change the caller can see, for the same reason a removal
		// does. Remove stays last, and only where the section allows it (the
		// environment and weather sections are the entity's reason to exist).
		// Sections without a scene key (none today) would get the copy/paste
		// pair greyed out rather than a menu that silently does nothing.
		const char* sceneKey = componentKeyForLabel(label);
		if (ImGui::BeginPopupContextItem())
		{
			const std::string clip     = sceneKey ? clipboardComponentKey() : std::string();
			const bool        canPaste = sceneKey && clip == sceneKey;
			if (ImGui::MenuItem("Copy Component", nullptr, false, sceneKey != nullptr) && sceneKey)
			{
				const std::string text = SceneSerializer{}.exportComponentText(world, entity, sceneKey);
				if (!text.empty()) ImGui::SetClipboardText(text.c_str());
			}
			EditorWidgets::helpForKey("Component/Copy Component");
			if (ImGui::MenuItem("Paste Component Values", nullptr, false, canPaste) && canPaste)
			{
				if (undo) undo->snapshotNow((std::string("Paste ") + label).c_str());
				if (const char* text = ImGui::GetClipboardText())
					SceneSerializer{}.importComponentText(world, entity, text);
				structuralChange = true;
			}
			EditorWidgets::helpForKey("Component/Paste Component Values");
			if (ImGui::MenuItem("Reset to Default", nullptr, false, sceneKey != nullptr) && sceneKey)
			{
				if (undo) undo->snapshotNow((std::string("Reset ") + label).c_str());
				SceneSerializer::resetComponentByKey(world, entity, sceneKey);
				structuralChange = true;
			}
			EditorWidgets::helpForKey("Component/Reset to Default");
			if (removable)
			{
				ImGui::Separator();
				if (ImGui::MenuItem("Remove Component"))
					removed = structuralChange = true;
				EditorWidgets::helpForKey("Component/Remove Component");
			}
			ImGui::EndPopup();
		}
		// On a placed prefab: which components carry something authored here,
		// right on the header, so the reader does not have to open the Prefab
		// Instance section to know which values would survive a sync.
		if (membership.any())
			if (const char* key = componentKeyForLabel(label))
			{
				const std::vector<std::string> props = membership.overriddenProperties(registry, key);
				if (!props.empty())
				{
					const char* badge = "(changed here)";
					ImGui::SameLine(ImGui::GetContentRegionMax().x - ImGui::CalcTextSize(badge).x
					                - ImGui::GetStyle().FramePadding.x);
					ImGui::TextColored(HE::Ed::Theme::AccentBright, "%s", badge);
					if (ImGui::IsItemHovered())
					{
						std::string list;
						for (const std::string& p : props)
						{
							if (!list.empty()) list += ", ";
							list += p;
						}
						ImGui::SetTooltip("Changed on this placement: %s.\nThe prefab's value does "
						                  "not reach these — revert them in the Prefab Instance "
						                  "section above.", list.c_str());
					}
				}
			}
		return open && !removed;
	};
	bool removed = false;

	// ── Name ────────────────────────────────────────────────────────────────
	// Belongs to the ENTITY, not to a component, so it is out of the way when a
	// single component is in focus.
	if (!quiet && !only)
	{
		if (auto* name = registry.try_get<NameComponent>(entity))
		{
			// The one switch for the whole entity, in front of its name: off
			// means not drawn, no script, no body, no sound — for this entity
			// and everything under it (InactiveComponent.h). Not for the
			// built-ins: the world root and the environment lights are the
			// scene's fixtures, not props. A click here is a click in this
			// window, so the press-to-capture above has the pre-state and
			// trackEdit commits it like any checkbox in the sections below.
			if (!world.isBuiltin(entity))
			{
				bool active = HE::isEntityActiveSelf(registry, entity);
				if (ImGui::Checkbox("##entity_active", &active))
					HE::setEntityActive(registry, entity, active);
				trackEdit();
				EditorWidgets::helpForKey("details.active");
				ImGui::SameLine();
			}
			char buf[256];
			std::strncpy(buf, name->name.c_str(), sizeof(buf) - 1);
			buf[sizeof(buf) - 1] = '\0';
			ImGui::SetNextItemWidth(-1.0f);
			if (ImGui::InputText("##entity_name", buf, sizeof(buf),
			                     ImGuiInputTextFlags_EnterReturnsTrue))
			{
				// Held by somebody else in the session: a request to the host,
				// not a local name that only this machine would ever show. Only
				// for the scene's world: a prefab editor's handles name other
				// entities, and its world is nobody's to lock.
				if (!(ctx.askHostToRename && &world == ctx.world && buf[0] != '\0' &&
				      name->name != buf &&
				      ctx.askHostToRename(entity, buf)))
				{
					if (undo) undo->snapshotNow("Rename Entity");
					world.renameEntity(entity, buf);
				}
			}
			// Off because of something above it: the box here is ticked, and
			// the entity is still not in the game — say which is the case.
			if (HE::isEntityActiveSelf(registry, entity) && !HE::isEntityActive(registry, entity))
			{
				ImGui::TextDisabled("(switched off through a parent)");
				EditorWidgets::helpForKey("details.active-through-parent");
			}
		}
		ImGui::Separator();

		// ── Prefab instance ──────────────────────────────────────────────────
		// Under the name and above every component: where this entity came
		// from and what was changed here — before the rows that might be
		// about to change more.
		if (membership.any())
			prefabInstanceSection(ctx, world, entity, membership, undo ? undo->revision() : 0);
	}

	// ── Environment / Sky (the "Sky" scene entity's EnvironmentComponent) ────
	// Shown whenever the selected entity carries an EnvironmentComponent (the Sky
	// entity). Edited here so it persists with the scene; pushed to the renderer each
	// frame by EditorApplication::pushEnvironment. Add/remove the Sky entity itself
	// from the Window ▸ Environment window.
	if (auto* env = registry.try_get<EnvironmentComponent>(entity))
	{
		// A scene can end up with more than one Sky (an old bug, or a stray paste).
		// Only the first is used — every consumer calls environmentEntity() — so
		// say which one you are looking at, otherwise editing the inert copy looks
		// like the settings simply do nothing.
		if (!quiet && (!only || std::strcmp(only, "Environment") == 0))
			inertEnvironmentNote(entity == world.environmentEntity(), "Sky");
		if (componentHeader("Environment", false, removed))
		{
			EditorWidgets::checkbox("Day-Night Cycle", &env->dayNightCycle); trackEdit();

			// Format the 0..1 time as a HH:MM clock shown inside the slider.
			int minutes = static_cast<int>(env->timeOfDay * 1440.0f) % 1440;
			if (minutes < 0) minutes += 1440;
			char clock[8];
			std::snprintf(clock, sizeof(clock), "%02d:%02d", minutes / 60, minutes % 60);
			if (Row::sliderFloat("Time of Day", &env->timeOfDay, 0.0f, 1.0f, clock,
			                     ImGuiSliderFlags_NoRoundToFormat))
				env->dayNightCycle = true;
			trackEdit();
			hint(env->dayNightCycle
				? "Drives the sun, sky & shadows."
				: "Move the slider to start a day-night cycle.");

			if (EditorWidgets::checkbox("Auto-Advance", &env->autoAdvance) && env->autoAdvance)
				env->dayNightCycle = true;
			trackEdit();
			// Day length is a property of the WORLD (how long a day lasts once time
			// runs), not of the switch that starts it — so it stays editable with
			// Auto-Advance off. Greying it out forced the user to enable the cycle
			// just to dial the length in, then switch it back off.
			Row::sliderFloat("Day Length", &env->cycleSeconds, 5.0f, 600.0f,
			                 "%.0f s", ImGuiSliderFlags_Logarithmic); trackEdit();
			if (!env->autoAdvance)
				hint("Takes effect once Auto-Advance is on.");

			// Seasons (Thema 330): one value for the year and what each season does to
			// this sky. The entries are laid over the values above when the sky is
			// drawn, nothing in this component is rewritten by them.
			if (subSection("Seasons", false)) {
			static const char* const kSeasonNames[kSeasonCount] = { "Spring", "Summer", "Autumn", "Winter" };
			Row::sliderFloat("Season", &env->season, 0.0f, 4.0f, "%.2f"); trackEdit();
			{
				const float s = wrapSeason(env->season);
				const int   a = static_cast<int>(s) % kSeasonCount;
				const int   pct = static_cast<int>((s - std::floor(s)) * 100.0f + 0.5f);
				if (pct == 0) hint("%s", kSeasonNames[a]);
				else          hint("%s, %d %% toward %s", kSeasonNames[a], pct, kSeasonNames[(a + 1) % kSeasonCount]);
			}
			for (int i = 0; i < kSeasonCount; ++i)
			{
				SeasonSky& sky = env->seasonSky[i];
				ImGui::PushID(i);
				EditorWidgets::subHeading(kSeasonNames[i]);
				// Shown as the noon sun's height in degrees; stored as the arc's lean, so an
				// entry nobody touched keeps its exact value.
				float height = glm::degrees(std::atan(1.0f / std::max(sky.sunTilt, 0.001f)));
				if (Row::sliderFloat("Sun Height", &height, 20.0f, 87.0f, "%.0f deg"))
					sky.sunTilt = std::clamp(1.0f / std::tan(glm::radians(height)), kSeasonSunTiltMin, kSeasonSunTiltMax);
				trackEdit();
				Row::sliderFloat("Daylight", &sky.daylight, kSeasonDaylightMin, kSeasonDaylightMax, "%.2f"); trackEdit();
				Row::colorEdit3("Light Color", &sky.lightColor.x); trackEdit();
				Row::colorEdit3("Sky Tint", &sky.skyTint.x); trackEdit();
				Row::sliderFloat("Cloud Offset", &sky.cloudOffset, -1.0f, 1.0f, "%+.2f"); trackEdit();
				ImGui::PopID();
			}
			ImGui::TreePop(); } // end Seasons

			if (subSection("Sun & Moon", true)) {
			// The same 0..255 fields as a light's Color: one colour format per panel.
			Row::colorEdit3("Sun Color",  &env->sunColor.x); trackEdit();
			Row::sliderFloat("Sun Brightness",  &env->sunIntensity,  0.0f, 10.0f); trackEdit();
			Row::colorEdit3("Moon Color", &env->moonColor.x); trackEdit();
			Row::sliderFloat("Moon Brightness", &env->moonIntensity, 0.0f, 10.0f); trackEdit();

			EditorWidgets::subHeading("Moon Phase");
			{
				float mp = env->moonPhase;
				const char* nm = (mp < 0.03f || mp > 0.97f) ? "New Moon" :
				                 mp < 0.22f ? "Waxing Crescent" :
				                 mp < 0.28f ? "First Quarter" :
				                 mp < 0.47f ? "Waxing Gibbous" :
				                 mp < 0.53f ? "Full Moon" :
				                 mp < 0.72f ? "Waning Gibbous" :
				                 mp < 0.78f ? "Last Quarter" : "Waning Crescent";
				if (Row::sliderFloat("Phase", &env->moonPhase, 0.0f, 1.0f, "%.3f")) trackEdit();
				hint("%s", nm);
				if (EditorWidgets::checkbox("Auto Lunar Cycle", &env->moonPhaseAuto)) trackEdit();
				hint("Advances the phase on its own — needs Auto-Advance above.");
				ImGui::BeginDisabled(!env->moonPhaseAuto);
				if (Row::sliderFloat("Lunar Cycle Length", &env->moonCycleDays, 1.0f, 60.0f, "%.1f days")) trackEdit();
				ImGui::EndDisabled();
			}

			ImGui::TreePop(); } // end Sun & Moon

			// These are always editable. A Weather preset (below) sets a whole set of
			// these values when applied / transitioning; otherwise they're yours to move.
			if (subSection("Clouds", true)) {
			Row::sliderFloat("Coverage", &env->cloudCoverage, 0.0f, 1.0f); trackEdit();
			hint("Full overcast dims the sun & fills with ambient light.");
			// Cloud render mode (OpenGL backend): sky-dome (cheap, infinite — no parallax)
			// vs 3D volumetric (world-anchored — clouds parallax as you move through the
			// scene). 3D exposes a height slider to match the world's unit scale.
			{
				const char* cloudModes[] = { "Sky-dome (default)", "3D volumetric (parallax)" };
				// A renderer that cannot draw the 3D clouds correctly (no full sky, no clouds-over-geometry
				// pass) shows the dome whatever the scene says: the switch is greyed out on the dome, and
				// the scene keeps its own value for a renderer that has them.
				const bool clouds3D = !ctx.renderer || ctx.renderer->Supports3DClouds();
				const int  effMode  = (clouds3D && env->cloudMode == 1) ? 1 : 0;
				int cmode = effMode;
				ImGui::BeginDisabled(!clouds3D);
				if (Row::combo("Render Mode", &cmode, cloudModes, 2)) { env->cloudMode = cmode; trackEdit(); }
				ImGui::EndDisabled();
				if (!clouds3D)
					hint("3D clouds are not available on this renderer; the sky dome is used. "
					     "The scene keeps its setting for renderers that support them.");
				if (effMode != 1)
				{
					Row::sliderFloat("Dome Cloud Height", &env->cloudDomeHeight, 0.25f, 3.0f, "%.2fx"); trackEdit();
					hint("How high the dome clouds look. 1 is the classic look; raise it and they "
					     "sit further up, smaller and slower against their size; lower it and they come close.");
				}
				if (effMode == 1)
				{
					Row::sliderFloat("Cloud Altitude", &env->cloudHeight, 20.0f, 2000.0f, "%.0f m"); trackEdit();
					hint("World altitude of the cloud deck — an absolute height, not a "
					     "distance above the camera: fly up to it and you pass through the "
					     "clouds and look down on them. Keep it above your playfield.");
					// Cloud look + life (3D only — the dome path keeps the classic formula).
					const char* cloudStyles[] = { "Classic (soft)", "Realistic (cumulus)" };
					int cstyle = (env->cloudStyle == 1) ? 1 : 0;
					if (Row::combo("Cloud Style", &cstyle, cloudStyles, 2)) { env->cloudStyle = cstyle; trackEdit(); }
					hint("Realistic: connected cauliflower shapes with flat bases, bright "
					     "sunlit tops over blue-grey bellies and a silver lining.");
					if (env->cloudStyle == 1)
					{
						const char* cloudTypes[] = { "Mixed cumulus", "Flat cumulus", "Towering cumulus",
						                             "Stratocumulus", "Cumulonimbus" };
						int ctype = std::clamp(env->cloudType, 0, 4);
						if (Row::combo("Cloud Type", &ctype, cloudTypes, 5)) { env->cloudType = ctype; trackEdit(); }
						hint("The kind of cloud: cell size and height profile. Coverage still sets how much "
						     "sky they fill.");
						if (EditorWidgets::checkbox("Clouds Shade Each Other", &env->cloudInterShadows)) trackEdit();
						hint("Extends the sun march so tall towers darken clouds behind them. "
						     "Slightly more expensive (scales with Quality).");
						Row::sliderFloat("Evolution", &env->cloudEvolution, 0.0f, 2.0f); trackEdit();
						hint("How alive the shapes are: 0 = frozen drift, 1 = natural boiling, "
						     "growth & wind shear, 2 = time-lapse.");
					}
				}
			}
			// Cloud quality (performance): scales the raymarch step counts + sun
			// light-march. Drop to Low on integrated GPUs / Apple Silicon Air if the
			// clouds are costing frames. (Metal first; other backends follow.)
			{
				const char* cloudQ[] = { "Low (fastest)", "Medium", "High (best)" };
				int q = (env->cloudQuality < 0) ? 0 : (env->cloudQuality > 2 ? 2 : env->cloudQuality);
				if (Row::combo("Quality", &q, cloudQ, 3)) { env->cloudQuality = q; trackEdit(); }
				hint("Lower = cheaper. Clouds are a top GPU cost; Low ~halves their step count.");
				if (EditorWidgets::checkbox("Low-res clouds", &env->lowResClouds)) trackEdit();
				hint("Draws the clouds at a quarter of the resolution and scales them up. "
				     "Saves the most in open-sky views; compare the frame time with it on "
				     "and off in the Profiler (F9).");
			}
			// Cloud appearance: tweak the look without re-rolling the pattern.
			Row::sliderFloat("Density", &env->cloudDensity, 0.2f, 2.5f); trackEdit();
			Row::sliderFloat("Fluffiness", &env->cloudFluffiness, 0.0f, 1.0f); trackEdit();
			Row::colorEdit3("Cloud Tint", &env->cloudTint.x); trackEdit();
			hint("Density thickens, fluffiness breaks the bodies into puffy cauliflower lumps.");
			Row::sliderFloat("Wind Direction", &env->windDirection, 0.0f, 360.0f, "%.0f\xc2\xb0"); trackEdit();
			Row::sliderFloat("Wind Speed", &env->windSpeed, 0.0f, 4.0f); trackEdit();
			// Cloud shadows: the layer projected along the sun onto the scene.
			if (EditorWidgets::checkbox("Cast Cloud Shadows", &env->cloudShadows)) trackEdit();
			hint("The cloud layer casts moving shadows onto the scene (sun-projected; "
			     "one small map pass per frame). Metal + OpenGL.");
			if (env->cloudShadows)
			{
				Row::sliderFloat("Shadow Strength", &env->cloudShadowStrength, 0.0f, 1.0f); trackEdit();
			}

			ImGui::TreePop(); } // end Clouds

			if (subSection("Contrails & Cirrus", false)) {
			Row::sliderFloat("Contrails", &env->contrailAmount, 0.0f, 1.0f); trackEdit();
			hint("Scattered vapour-trail lines to fill a clear daytime sky; fade as clouds build.");
			Row::sliderFloat("Cirrus", &env->cirrusAmount, 0.0f, 1.0f); trackEdit();
			ImGui::BeginDisabled(env->cirrusAmount <= 0.0f);
			Row::sliderFloat("Cirrus Seed", &env->cirrusSeed, 0.0f, 50.0f, "%.1f"); trackEdit();
			ImGui::EndDisabled();
			hint("Thin high wispy clouds. Intensity = cover, seed re-rolls the pattern (OpenGL).");

			ImGui::TreePop(); } // end Contrails & Cirrus

			if (subSection("Sun Effects", false)) {
			Row::sliderFloat("God Rays", &env->godRays, 0.0f, 1.0f); trackEdit();
			hint("Warm crepuscular glow where sunlight breaks through gaps in the cloud cover. "
			     "Needs broken cloud (Coverage > 0) and the sun up; off when overcast or clear.");
			Row::sliderFloat("Lens Flare", &env->lensFlare, 0.0f, 1.0f); trackEdit();
			hint("Camera lens flare for the sun: core, ghost discs and a halo along the "
			     "sun\xe2\x86\x92screen-centre axis. Fades when the sun is off-screen, below the "
			     "horizon, or occluded. A camera artifact.");

			ImGui::TreePop(); } // end Sun Effects

			if (subSection("Atmospheric Fog", false)) {
			Row::sliderFloat("Density##fog", &env->fogDensity, 0.0f, 0.15f, "%.3f"); trackEdit();
			ImGui::BeginDisabled(env->fogDensity <= 0.0f);
			Row::sliderFloat("Ground Hugging", &env->fogHeightFalloff, 0.0f, 1.0f); trackEdit();
			ImGui::EndDisabled();
			hint("Distant objects blend into the horizon (warm at sunset).");

			// Volumetric fog (Thema 225): a froxel-grid volume with light shafts and
			// shadows instead of the flat per-pixel blend above, past this distance
			// the analytic formula still takes over. Greyed out on a backend that
			// has not implemented it yet (IRenderer::Capabilities::supportsVolumetricFog)
			// — the mode stays whatever the scene authored, it just renders with the
			// analytic fallback until the backend catches up.
			const bool fogVolSupported = ctx.renderer && ctx.renderer->GetCapabilities().supportsVolumetricFog;
			ImGui::BeginDisabled(!fogVolSupported);
			{
				const char* fogModes[] = { "Analytic (today)", "Volumetric" };
				int fogMode = (env->fogMode == 1) ? 1 : 0;
				if (Row::combo("Mode##fogvol", &fogMode, fogModes, 2)) { env->fogMode = fogMode; trackEdit(); }
			}
			ImGui::EndDisabled();
			if (!fogVolSupported)
				hint("This backend does not render volumetric fog yet; a scene with it "
				     "picked still loads and plays, with the Density fog above standing in.");
			else
				hint("Froxel-grid fog with sun/light shafts and in-volume shadow, instead "
				     "of the flat per-pixel blend. Past Volume Distance the Density fog "
				     "above continues seamlessly.");

			ImGui::BeginDisabled(!fogVolSupported || env->fogMode != 1);
			{
				const char* fogQ[] = { "Low", "Medium", "High" };
				int fogQuality = std::clamp(env->fogQuality, 0, 2);
				if (Row::combo("Quality##fogvol", &fogQuality, fogQ, 3)) { env->fogQuality = fogQuality; trackEdit(); }
				hint("Froxel grid size. Higher resolves finer shafts and bank edges; costs more GPU time.");

				Row::sliderFloat("Volume Distance", &env->fogVolumeDistance, 16.0f, 512.0f, "%.0f m"); trackEdit();
				hint("How far the volume reaches before the Density fog above takes over. "
				     "Clamped to the directional shadow distance, so the volume is never "
				     "without a shadow map to sample.");

				Row::colorEdit3("Albedo##fogvol", &env->fogAlbedo.x); trackEdit();
				hint("Scattering tint. White scatters the sky/sun colour unchanged; a tint "
				     "colours the fog itself, like dust or smoke.");

				Row::sliderFloat("Anisotropy", &env->fogAnisotropy, -0.9f, 0.9f, "%.2f"); trackEdit();
				hint("Henyey-Greenstein phase: negative scatters back toward the camera, "
				     "positive forms a bright shaft looking toward the sun.");

				Row::sliderFloat("Noise Amount", &env->fogNoiseAmount, 0.0f, 1.0f); trackEdit();
				hint("0 keeps the pure height formula; higher breaks it up into drifting "
				     "wisps and clearer patches.");
				ImGui::BeginDisabled(env->fogNoiseAmount <= 0.0f);
				Row::sliderFloat("Noise Scale", &env->fogNoiseScale, 5.0f, 200.0f, "%.0f m"); trackEdit();
				ImGui::EndDisabled();
				hint("World size of one noise period. Small = fine wisps, large = broad "
				     "patches of thicker/thinner fog.");

				Row::sliderFloat("Bank Density", &env->fogBankDensity, 0.0f, 1.0f, "%.3f"); trackEdit();
				hint("A ground-hugging fog bank, on top of the height fog above — valley "
				     "mist or a lake-bed haze with its own edges.");
				ImGui::BeginDisabled(env->fogBankDensity <= 0.0f);
				Row::dragFloat("Bank Base", &env->fogBankBaseY, 0.1f, -1000.0f, 1000.0f, "%.1f m"); trackEdit();
				hint("World Y of the bank's lower edge.");
				Row::dragFloat("Bank Thickness", &env->fogBankThickness, 0.1f, 0.1f, 200.0f, "%.1f m"); trackEdit();
				hint("How tall the bank stands; its top edge is soft and noise-eroded, not a hard line.");
				ImGui::EndDisabled();

				Row::sliderFloat("Local Light Scatter", &env->fogLocalLightScatter, 0.0f, 2.0f, "%.2f"); trackEdit();
				hint("How much point/spot lights scatter in the volume, on top of the sun/moon. 0 = off.");
			}
			ImGui::EndDisabled();

			ImGui::TreePop(); } // end Atmospheric Fog

			if (subSection("Precipitation & Ground", false)) {
			Row::sliderFloat("Rain", &env->rainAmount, 0.0f, 1.0f); trackEdit();
			Row::sliderFloat("Snow", &env->snowAmount, 0.0f, 1.0f); trackEdit();
			Row::sliderFloat("Wetness", &env->wetness, 0.0f, 1.0f); trackEdit();
			hint("Rain/snow spawn particles; wetness darkens & snow whitens the ground.");

			ImGui::TreePop(); } // end Precipitation & Ground

			if (subSection("Stars & Milky Way", false)) {
			Row::sliderFloat("Star Brightness", &env->starBrightness, 0.0f, 3.0f); trackEdit();
			Row::colorEdit3("Star Color", &env->starColor.x); trackEdit();
			Row::sliderFloat("Star Amount", &env->starDensity, 0.0f, 1.0f); trackEdit();
			Row::sliderFloat("Star Size", &env->starSize, 0.3f, 2.5f); trackEdit();
			Row::sliderFloat("Size Variation", &env->starSizeVariation, 0.0f, 1.0f); trackEdit();
			Row::sliderFloat("Star Glow", &env->starGlow, 0.0f, 3.0f); trackEdit();
			Row::sliderFloat("Twinkle", &env->starTwinkle, 0.0f, 1.0f); trackEdit();
			Row::sliderFloat("Milky Way", &env->milkyWayIntensity, 0.0f, 1.0f); trackEdit();
			Row::sliderFloat("Shooting Stars", &env->shootingStars, 0.0f, 1.0f); trackEdit();
			hint("Occasional meteors streak across the night sky; higher = more frequent. "
			     "Night only. Stars, Milky Way & nebula turn with the day-night cycle.");

			ImGui::TreePop(); } // end Stars & Milky Way

			if (subSection("Nebula", false)) {
			// "##neb" the way "Density##fog" already does it: the tree node keeps
			// the ImGui ids apart on its own, but the help lookup is by label
			// within the COMPONENT, and this component has three Intensities and
			// two Coverages. The suffix is what tells the tooltips apart.
			Row::sliderFloat("Intensity##neb", &env->nebulaIntensity, 0.0f, 1.0f); trackEdit();
			Row::sliderFloat("Coverage##neb", &env->nebulaCoverage, 0.0f, 1.0f); trackEdit();
			{
				// Combo index == nebulaQuality (0 Performance, 1 High, 2 Max).
				int nebQ = env->nebulaQuality < 0 ? 0 : (env->nebulaQuality > 2 ? 2 : env->nebulaQuality);
				if (Row::comboZ("Fidelity", &nebQ,
				    "High Performance (lighter)\0High Fidelity (detailed)\0Max Quality (most detail)\0"))
				{ env->nebulaQuality = nebQ; trackEdit(); }
				if (nebQ == 2)
					hint("Extra filament octaves + crisper lines (night sky; pricier). Metal/OpenGL.");
			}
			Row::sliderFloat("Seed##neb", &env->nebulaSeed, 0.0f, 50.0f, "%.1f"); trackEdit();
			Row::colorEdit3("Nebula Color 1", &env->nebulaColor.x);  trackEdit();
			Row::colorEdit3("Nebula Color 2", &env->nebulaColor2.x); trackEdit();
			Row::colorEdit3("Nebula Color 3", &env->nebulaColor3.x); trackEdit();

			ImGui::TreePop(); } // end Nebula

			if (subSection("Aurora", false)) {
			Row::sliderFloat("Intensity##aur", &env->auroraIntensity, 0.0f, 1.0f); trackEdit();
			Row::colorEdit3("Color (base)", &env->auroraColor.x);    trackEdit();
			Row::colorEdit3("Color (top)",  &env->auroraColorTop.x); trackEdit();
			ImGui::BeginDisabled(env->auroraIntensity <= 0.0f);
			Row::sliderFloat("Height", &env->auroraHeight, 0.0f, 1.0f); trackEdit();
			Row::sliderFloat("Fragmentation", &env->auroraFragmentation, 0.0f, 1.0f); trackEdit();
			ImGui::EndDisabled();
			hint("Night only — fades out as the sun rises. Height sets the band's altitude, "
			     "Fragmentation how much the curtain breaks up.");
			ImGui::TreePop(); } // end Aurora
		}
		if (!quiet && !only) ImGui::Separator();
	}

	// ── Weather (its own "Weather" scene entity; drives the Sky's clouds/fog/wind) ──
	if (registry.all_of<WeatherComponent>(entity))
	{
		if (auto* w = registry.try_get<WeatherComponent>(entity))
		{
			if (!quiet && (!only || std::strcmp(only, "Weather") == 0))
				inertEnvironmentNote(entity == world.weatherEntity(), "Weather");
			if (componentHeader("Weather", false, removed))
			{
				// The Details dock is narrow, and a good deal of what the sections
				// below print is prose or a path rather than a label: "Transitioning
				// Overcast -> Snow", a material's full content path, a skeletal
				// mesh's asset name. Without a wrap position ImGui draws such a line
				// straight past the right edge and clips it, so the reader gets its
				// beginning and no sign that there is more — the same defect as a
				// sideways scrollbar, only without the scrollbar to admit it.
				//
				// Pushed per SECTION rather than once for the whole panel, which is
				// the usual place: the wrap must be popped before this window's
				// ImGui::End(), and here that End() sits 1000 lines down, with a
				// second one in the early return at the top. A guard spanning the
				// body would be destroyed AFTER End() and pop on whatever window is
				// current by then — for a top-level panel, none at all. Every
				// component section is already a scope that closes in time, so the
				// guards live in the ones that actually print text. Sections built
				// purely from Row:: controls and checkboxes get none: those labels
				// are drawn by RenderText, which ignores the wrap position.
				EditorWidgets::WrapText wrap;

				const char* kinds[] = { "Clear","Cloudy","Overcast","Foggy","Rain","Storm","Snow" };
				int target = static_cast<int>(w->targetKind);
				if (Row::combo("Preset", &target, kinds, IM_ARRAYSIZE(kinds)))
				{
					w->targetKind = static_cast<WeatherKind>(target);
					trackEdit();
				}
				Row::sliderFloat("Intensity",  &w->intensity, 0.0f, 1.0f); trackEdit();
				Row::sliderFloat("Transition", &w->transitionDuration, 0.0f, 30.0f, "%.1f s"); trackEdit();
				EditorWidgets::checkbox("Auto-Cycle", &w->autoCycle); trackEdit();
				ImGui::BeginDisabled(!w->autoCycle);
				Row::sliderFloat("Cycle Time", &w->cycleSeconds, 5.0f, 600.0f, "%.0f s",
				                 ImGuiSliderFlags_Logarithmic); trackEdit();
				ImGui::EndDisabled();
				hint("Picking a preset sets every value below; each one stays editable, so "
				     "you can take over any of them afterwards.");

				// ── Every value of the weather on its own ───────────────────────────
				// The sliders edit the live Sky values (the same ones the Sky's own panel
				// shows) — a preset writes them, and WeatherSystem leaves a value alone from
				// the moment you move it, until the next preset pick takes everything back.
				// Thunder lives on the weather itself and follows the same rule.
				EditorWidgets::subHeading("Conditions");
				{
					const Entity envEnt = world.environmentEntity();
					EnvironmentComponent* wenv = (envEnt != entt::null && registry.valid(envEnt))
						? registry.try_get<EnvironmentComponent>(envEnt) : nullptr;
					if (wenv)
					{
						Row::sliderFloat("Cloud Coverage", &wenv->cloudCoverage, 0.0f, 1.0f); trackEdit();
						Row::sliderFloat("Fog Density##wx", &wenv->fogDensity, 0.0f, 0.15f, "%.3f"); trackEdit();
						Row::sliderFloat("Wind Speed##wx", &wenv->windSpeed, 0.0f, 4.0f); trackEdit();
						Row::sliderFloat("Rain##wx", &wenv->rainAmount, 0.0f, 1.0f); trackEdit();
						Row::sliderFloat("Snow##wx", &wenv->snowAmount, 0.0f, 1.0f); trackEdit();
						Row::sliderFloat("Wetness##wx", &wenv->wetness, 0.0f, 1.0f); trackEdit();
					}
					else
						hint("No Sky in the scene — add one (Window » Environment) to dial the "
						     "clouds, fog, wind, rain, snow and wetness.");
					Row::sliderFloat("Thunder", &w->thunder, 0.0f, 1.0f); trackEdit();
				}

				EditorWidgets::subHeading("Current State");
				if (w->currentKind != w->targetKind)
					ImGui::Text("Transitioning %s -> %s",
					            kinds[static_cast<int>(w->currentKind)],
					            kinds[static_cast<int>(w->targetKind)]);
				else
					ImGui::Text("Current: %s", kinds[static_cast<int>(w->currentKind)]);
				hint("Cloud %.2f  Fog %.3f  Wind %.2f  Precip %.2f",
				     w->curCloudCoverage, w->curFogDensity,
				     w->curWindSpeed, w->curPrecip);

				// What MATERIALS read from the weather (the material graph's Weather node,
				// MF_WeatherPuddles / MF_WeatherSnow): set by hand, not by the presets.
				EditorWidgets::subHeading("Surface");
				Row::sliderFloat("Puddles",     &w->puddleAmount, 0.0f, 1.0f); trackEdit();
				Row::sliderFloat("Puddle Size", &w->puddleSize,   0.5f, 100.0f, "%.1f m",
				                 ImGuiSliderFlags_Logarithmic); trackEdit();
				Row::sliderFloat("Snow Cover",  &w->snowCover,    0.0f, 1.0f); trackEdit();
				hint("Read by materials through the Weather node — the auto landscape takes "
				     "its puddles, their size and its ground snow from these.");

				EditorWidgets::subHeading("Precipitation");
				Row::dragInt("Max Rain Particles", &w->maxRainParticles, 10.0f, 0, 20000); trackEdit();
				Row::dragInt("Max Snow Particles", &w->maxSnowParticles, 10.0f, 0, 20000); trackEdit();
				Row::dragFloat("Ground Y", &w->groundLevel, 0.1f, -1000.0f, 1000.0f,
				               "%.1f"); trackEdit();
				hint("Drops collide via physics in Play; else they die at Ground Y (the "
				     "fallback floor).");

				// Weather sounds (WeatherAudio). Every slot is optional: empty plays the
				// EngineContent default, a dropped audio .hasset replaces just that one.
				EditorWidgets::subHeading("Sound");
				EditorWidgets::checkbox("Weather Sounds", &w->soundEnabled); trackEdit();
				ImGui::BeginDisabled(!w->soundEnabled);
				Row::sliderFloat("Volume##wxs", &w->soundVolume, 0.0f, 1.0f); trackEdit();
				std::string wxBus = w->soundBus;
				if (busRow(ctx, "Bus##wxs", wxBus)) { if (undo) undo->snapshotNow(); w->soundBus = wxBus; }
				// An empty slot plays the engine's sound (Engine/Audio/Weather), so it says
				// which; the entry behind each slot says how it behaves.
				EditorWidgets::assetDropSlot(ctx, "Rain", w->rainSound,
					HE::AssetType::Audio, "wxrain", "(default: Rain)",
					/*rejectNoun=*/nullptr, /*showClear=*/true, /*undo=*/true, "Weather/Rain Sound");
				EditorWidgets::assetDropSlot(ctx, "Wind", w->windSound,
					HE::AssetType::Audio, "wxwind", "(default: Wind)",
					/*rejectNoun=*/nullptr, /*showClear=*/true, /*undo=*/true, "Weather/Wind Sound");
				EditorWidgets::assetDropSlot(ctx, "Snow", w->snowSound,
					HE::AssetType::Audio, "wxsnow", "(default: Snow)",
					/*rejectNoun=*/nullptr, /*showClear=*/true, /*undo=*/true, "Weather/Snow Sound");
				EditorWidgets::assetDropSlot(ctx, "Storm", w->stormSound,
					HE::AssetType::Audio, "wxstorm", "(default: Storm)",
					/*rejectNoun=*/nullptr, /*showClear=*/true, /*undo=*/true, "Weather/Storm Sound");
				// Thunder: one roll per lightning strike, a random distance away.
				EditorWidgets::assetDropSlot(ctx, "Thunder", w->thunderSound,
					HE::AssetType::Audio, "thunder", "(default: Thunder)",
					/*rejectNoun=*/nullptr, /*showClear=*/true, /*undo=*/true, "Weather/Thunder Sound");
				ImGui::EndDisabled();
				hint("The beds fade with the weather by themselves: rain and snow with how much "
				     "falls, wind with the wind speed, storm with wind and rain together. An "
				     "empty slot plays the engine's sound; drop an audio asset to replace it. "
				     "The bus falls back to the clip's own, then master.");

			}
			if (!quiet && !only) ImGui::Separator();
		}
	}

	// ── Transform ───────────────────────────────────────────────────────────
	if (auto* t = registry.try_get<TransformComponent>(entity))
	{
		if (componentHeader("Transform", true, removed))
		{
			bool changed = false;
			changed |= Row::dragFloat3("Position", &t->position.x, 0.05f); trackEdit();
			changed |= Row::dragFloat3("Rotation", &t->rotation.x, 0.5f);  trackEdit();
			changed |= Row::dragFloat3("Scale",    &t->scale.x,    0.05f); trackEdit();
			if (changed) t->dirty = true;
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<TransformComponent>(entity); }

		// ── Mobility (the entity-cooking override), right under the Transform it is about ──
		// One switch: Movable or Static. An entity without the component shows what the engine
		// derives for it (Static when nothing blocks cooking); a click then writes the component.
		if (componentHeader("Mobility", false, removed))
		{
			MobilityComponent* mob = registry.try_get<MobilityComponent>(entity);
			const bool isStatic = mob ? mob->mode == MobilityComponent::Mode::Static
			                          : HE::analyzeCookability(registry, entity).cookable();
			Row::labelCell("Mobility##mobilityrow");   // the label column of the Details panel, no-op elsewhere
			if (EditorWidgets::button(isStatic ? "Static##mobility" : "Movable##mobility", ImVec2(-FLT_MIN, 0.0f)))
			{
				if (undo) undo->snapshotNow("Mobility");
				if (!mob) { mob = &registry.emplace<MobilityComponent>(entity); structuralChange = true; }
				mob->mode = isStatic ? MobilityComponent::Mode::Movable : MobilityComponent::Mode::Static;
			}
		}
	}

	// ── Tags (World.Entity.hasTag) ──────────────────────────────────────────
	// The labels a script asks about. Kept sorted and unique, as the serializer
	// and the API keep them; removing the last one leaves an empty component,
	// which the scene file does not write.
	if (auto* tg = registry.try_get<TagComponent>(entity))
	{
		if (componentHeader("Tags", true, removed))
		{
			for (size_t i = 0; i < tg->tags.size(); ++i)
			{
				ImGui::PushID(static_cast<int>(i));
				ImGui::AlignTextToFramePadding();
				ImGui::TextUnformatted(tg->tags[i].c_str());
				ImGui::SameLine();
				if (EditorWidgets::button("Remove##tag"))
				{
					if (undo) undo->snapshotNow("Remove Tag");
					tg->tags.erase(tg->tags.begin() + static_cast<std::ptrdiff_t>(i));
					ImGui::PopID();
					break;
				}
				ImGui::PopID();
			}
			static std::string s_newTag;
			Row::inputText("New Tag##tag", &s_newTag);
			if (EditorWidgets::button("Add##tag") && !s_newTag.empty())
			{
				if (undo) undo->snapshotNow("Add Tag");
				auto at = std::lower_bound(tg->tags.begin(), tg->tags.end(), s_newTag);
				if (at == tg->tags.end() || *at != s_newTag) tg->tags.insert(at, s_newTag);
				s_newTag.clear();
			}
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<TagComponent>(entity); }
	}

	// ── Transform 2D ────────────────────────────────────────────────────────
	if (auto* t = registry.try_get<Transform2DComponent>(entity))
	{
		if (componentHeader("Transform 2D", true, removed))
		{
			bool changed = false;
			changed |= Row::dragFloat2("Position##2d", &t->position.x, 0.05f); trackEdit();
			changed |= Row::dragFloat("Rotation##2d",  &t->rotation,   0.5f);  trackEdit();
			changed |= Row::dragFloat2("Scale##2d",    &t->scale.x,    0.05f); trackEdit();
			if (changed) t->dirty = true;
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<Transform2DComponent>(entity); }
	}

	// ── Mesh ────────────────────────────────────────────────────────────────
	if (auto* m = registry.try_get<MeshComponent>(entity))
	{
		if (componentHeader("Mesh", true, removed))
		{
			// ── Mesh asset slot — drop a StaticMesh .hasset here ──────────────
			// This was a read-only label, so a Mesh component added from "Add
			// Component" could never be pointed at an asset: it kept a null UUID
			// and silently rendered the fallback cube — which reads as "my engine
			// cube didn't come back" after a save/reload. Same drop-target shape
			// as the Material slot further down.
			EditorWidgets::assetDropSlot(ctx, "Asset", m->meshAssetId,
				HE::AssetType::StaticMesh, "meshslot",
				"(none — drop a mesh here; renders fallback cube)", "static mesh",
				/*showClear=*/true);
			// LOD Bias reaches RenderObject::lod and stops there — no backend and
			// no LODSystem reads it, LOD selection is purely distance-based. Shown
			// disabled rather than removed: it is serialized authoring data, and a
			// control that silently does nothing is the worse of the two.
			ImGui::BeginDisabled();
			int lod = m->lodBias;
			if (Row::inputInt("LOD Bias", &lod))
				m->lodBias = static_cast<uint8_t>(std::clamp(lod, 0, 255));
			ImGui::EndDisabled();
			if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
				ImGui::SetTooltip("Not implemented — LOD level is chosen by camera distance "
				                  "(LOD Component) only.");
			EditorWidgets::checkbox("Visible",         &m->visible); trackEdit();
			EditorWidgets::checkbox("Casts Shadow",    &m->castsShadow); trackEdit();
			EditorWidgets::checkbox("Receives Shadow", &m->receivesShadow); trackEdit();
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip("Off means the surface is lit as if nothing shadowed it: "
				                  "cascades, the point/spot atlas and the ray-traced masks "
				                  "are all skipped for it. Forward path only — the deferred "
				                  "resolve has no free G-buffer channel for the flag.");
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<MeshComponent>(entity); }
	}

	// ── Skeletal Mesh ────────────────────────────────────────────────────────
	if (auto* sm = registry.try_get<SkeletalMeshComponent>(entity))
	{
		if (componentHeader("Skeletal Mesh", true, removed))
		{
			EditorWidgets::WrapText wrap;   // asset names outgrow this dock easily
			if (sm->meshAssetId == HE::UUID{})
				ImGui::TextDisabled("Asset: (none)");
			else if (ctx.contentManager)
			{
				const SkeletalMeshAsset* asset = ctx.contentManager->getSkeletalMesh(sm->meshAssetId);
				ImGui::Text("Asset: %s", asset ? asset->name.c_str() : "(not loaded)");
				if (asset)
					ImGui::Text("Joints: %d | Bone matrices: %d",
					    (int)asset->skeleton.size(), (int)sm->boneMatrices.size());
			}
			EditorWidgets::checkbox("Visible",         &sm->visible);        trackEdit();
			EditorWidgets::checkbox("Casts Shadow",    &sm->castsShadow);    trackEdit();
			EditorWidgets::checkbox("Receives Shadow", &sm->receivesShadow); trackEdit();
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip("Off means the surface is lit as if nothing shadowed it. "
				                  "Forward path only — the deferred resolve has no free "
				                  "G-buffer channel for the flag.");

			// Drag-drop asset slot
			if (EditorWidgets::assetDropSlot(ctx, "Asset", sm->meshAssetId,
					HE::AssetType::SkeletalMesh, "smslot")
				== EditorWidgets::SlotAction::Assigned)
				sm->dirty = true;
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<SkeletalMeshComponent>(entity); }
	}

	// ── Animator ────────────────────────────────────────────────────────────
	if (auto* an = registry.try_get<AnimatorComponent>(entity))
	{
		if (componentHeader("Animator", true, removed))
		{
			EditorWidgets::WrapText wrap;
			// Clip asset slot
			EditorWidgets::assetDropSlot(ctx, "Clip", an->clipAssetId,
				HE::AssetType::AnimationClip, "animslot");
			const AnimationClipAsset* cur = (an->clipAssetId != HE::UUID{} && ctx.contentManager)
				? ctx.contentManager->getAnimationClip(an->clipAssetId) : nullptr;

			// Playback controls
			Row::dragFloat("Speed##an",    &an->playbackSpeed, 0.01f, -4.0f, 4.0f, "%.2f"); trackEdit();
			Row::dragFloat("Time##an",     &an->playbackTime,  0.01f,  0.0f, 999.0f, "%.3f s"); trackEdit();
			EditorWidgets::checkbox("Looping##an",   &an->looping); trackEdit();
			ImGui::SameLine();
			EditorWidgets::checkbox("Playing##an",   &an->playing); trackEdit();

			if (cur)
				ImGui::Text("Duration: %.3f s  |  Channels: %d",
					cur->duration, (int)cur->channels.size());
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<AnimatorComponent>(entity); }
	}

	// ── Animator Blend ───────────────────────────────────────────────────────
	if (auto* ab = registry.try_get<AnimatorBlendComponent>(entity))
	{
		if (componentHeader("Animator Blend", true, removed))
		{
			auto clipSlot = [&](const char* label, HE::UUID& slotId)
			{
				EditorWidgets::assetDropSlot(ctx, label, slotId,
					HE::AssetType::AnimationClip, /*idSuffix=*/label);
			};

			clipSlot("Clip A", ab->clipAId);
			clipSlot("Clip B", ab->clipBId);
			Row::sliderFloat("Blend##ab",  &ab->blendAlpha,    0.0f, 1.0f, "%.2f"); trackEdit();
			Row::dragFloat("Speed##ab",    &ab->playbackSpeed, 0.01f, -4.0f, 4.0f, "%.2f"); trackEdit();
			Row::dragFloat("Time##ab",     &ab->playbackTime,  0.01f,  0.0f, 999.0f, "%.3f s"); trackEdit();
			EditorWidgets::checkbox("Looping##ab",   &ab->looping); trackEdit();
			ImGui::SameLine();
			EditorWidgets::checkbox("Playing##ab",   &ab->playing); trackEdit();
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<AnimatorBlendComponent>(entity); }
	}

	// ── Animator State Machine ──────────────────────────────────────────────
	// The graph (states/transitions/default params) lives in an
	// AnimatorStateMachineAsset (authored in the Animator State Machine Editor
	// tab, opened by double-clicking the .hasset in the Content Browser — same
	// "asset instead of inline fields" move Material/ParticleSystem made) — this
	// section is just the asset slot + per-instance runtime state.
	if (auto* asm_ = registry.try_get<AnimatorStateMachineComponent>(entity))
	{
		if (componentHeader("Animator State Machine", true, removed))
		{
			EditorWidgets::WrapText wrap;   // state names are authored free text
			// Both assigning and clearing re-resolve the state machine's config.
			// Slot id "asmslot", not "smslot": the Skeletal Mesh section above uses
			// that one, and an entity with both components would put two items with
			// the same ImGui id in this window as soon as their labels matched.
			if (EditorWidgets::assetDropSlot(ctx, "Asset", asm_->stateMachineAssetId,
					HE::AssetType::AnimatorStateMachine, "asmslot",
					"(none — drop a state machine here)", "animator state machine",
					/*showClear=*/true) != EditorWidgets::SlotAction::None)
				AnimationStateMachineSystem::markConfigDirty(*asm_);

			Row::labelText("Current##sm", "%s",
				asm_->currentStateName.empty() ? "(none)" : asm_->currentStateName.c_str());
			Row::dragFloat("Speed##sm", &asm_->playbackSpeed, 0.01f, -4.0f, 4.0f, "%.2f"); trackEdit();
			if (asm_->inTransition)
			{
				Row::labelText("Transitioning To##sm", "%s", asm_->transitionTarget.c_str());
				const float pct = asm_->transitionDuration > 0.0f
					? asm_->transitionElapsed / asm_->transitionDuration : 0.0f;
				ImGui::ProgressBar(std::min(pct, 1.0f), ImVec2(-1, 0), "crossfade");
			}
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<AnimatorStateMachineComponent>(entity); }
	}

	// ── Root Motion ─────────────────────────────────────────────────────────
	// One section for all three animators above: whichever of them poses this
	// entity, its clip's root motion is taken out of the pose here and put onto
	// the entity instead. Which is why this is a component of its own and not a
	// group of fields on each of the three.
	if (auto* rmc = registry.try_get<RootMotionComponent>(entity))
	{
		if (componentHeader("Root Motion", true, removed))
		{
			EditorWidgets::WrapText wrap;   // the joint name is authored free text

			static const char* kModes[] = { "Off", "Transform", "Character Controller" };
			int mode = static_cast<int>(rmc->mode);
			if (Row::combo("Mode##rm", &mode, kModes, IM_ARRAYSIZE(kModes)))
			{ rmc->mode = static_cast<RootMotionComponent::Mode>(mode); trackEdit(); }

			Row::inputText("Root Joint##rm", &rmc->options.rootJointName); trackEdit();
			EditorWidgets::checkbox("Translation XZ##rm", &rmc->options.extractTranslationXZ); trackEdit();
			ImGui::SameLine();
			EditorWidgets::checkbox("Translation Y##rm",  &rmc->options.extractTranslationY);  trackEdit();
			EditorWidgets::checkbox("Yaw##rm",            &rmc->options.extractYaw);           trackEdit();

			static const char* kLocks[] = { "Zero", "First Frame", "Translation Only" };
			int lock = static_cast<int>(rmc->options.lock);
			if (Row::combo("Lock##rm", &lock, kLocks, IM_ARRAYSIZE(kLocks)))
			{ rmc->options.lock = static_cast<HE::RootMotionLock>(lock); trackEdit(); }

			// The readout is the only way to tell "the clip carries nothing" from
			// "the joint name is wrong" without reading the log.
			Row::labelText("Last Delta##rm", "%.3f, %.3f, %.3f  |  %.2f°",
				rmc->lastDelta.x, rmc->lastDelta.y, rmc->lastDelta.z, rmc->lastYawDelta);
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<RootMotionComponent>(entity); }
	}

	// ── Animation Layers ────────────────────────────────────────────────────
	// Poses laid on top of whichever of the three animators above posed this
	// entity: an upper-body reload over a run, an aim offset over an idle. Like
	// Root Motion, one section for all three of them, and for the same reason.
	if (auto* alc = registry.try_get<AnimationLayerComponent>(entity))
	{
		if (componentHeader("Animation Layers", true, removed))
		{
			EditorWidgets::WrapText wrap;   // layer names are authored free text

			int removeLayer = -1;
			for (size_t i = 0; i < alc->layers.size(); ++i)
			{
				auto& l = alc->layers[i];
				ImGui::PushID(static_cast<int>(i));
				EditorWidgets::subHeading(("Layer " + std::to_string(i + 1)).c_str());

				// The name is what the scripting API addresses, so it comes
				// first. Edited in place like every other InputText row here
				// (Root Joint above does the same): a script naming this layer
				// misses it for the keystrokes between "U" and "UpperBody", which
				// is the same half-typed window every named thing in the editor
				// has and not worth a scratch buffer of its own.
				Row::inputText("Name##al", &l.name); trackEdit();

				static const char* kModes[] = { "Override", "Additive" };
				int mode = static_cast<int>(l.mode);
				if (Row::combo("Mode##al", &mode, kModes, IM_ARRAYSIZE(kModes)))
				{ l.mode = HE::layerBlendModeFromInt(mode); trackEdit(); }

				static const char* kSources[] = { "Clip", "Blend Space" };
				int source = static_cast<int>(l.source);
				if (Row::combo("Source##al", &source, kSources, IM_ARRAYSIZE(kSources)))
				{ l.source = AnimationLayerComponent::Layer::sourceFromInt(source); trackEdit(); }

				if (l.source == AnimationLayerComponent::Layer::Source::BlendSpace)
					EditorWidgets::assetDropSlot(ctx, "Blend Space", l.blendSpaceId,
						HE::AssetType::BlendSpace, "albs",
						"(none — this layer poses nothing)", "blend space",
						/*showClear=*/true);
				else
					EditorWidgets::assetDropSlot(ctx, "Clip", l.clipId,
						HE::AssetType::AnimationClip, "alclip");
				// Changing the mask must invalidate the resolution cache. The
				// cache checks the ids itself, so this is belt to that braces —
				// but the flag is what makes the change land in the SAME frame.
				if (EditorWidgets::assetDropSlot(ctx, "Mask", l.maskId,
						HE::AssetType::BoneMask, "almask",
						"(none — the whole skeleton)", "bone mask",
						/*showClear=*/true) != EditorWidgets::SlotAction::None)
					alc->masksDirty = true;

				Row::sliderFloat("Weight##al", &l.weight, 0.0f, 1.0f, "%.2f"); trackEdit();

				if (l.mode == HE::LayerBlendMode::Additive)
				{
					EditorWidgets::assetDropSlot(ctx, "Reference Clip", l.additiveRefClipId,
						HE::AssetType::AnimationClip, "alref",
						"(none — this layer's own clip)", "animation clip",
						/*showClear=*/true);
					Row::dragFloat("Reference Time##al", &l.additiveRefTime, 0.01f, 0.0f, 999.0f, "%.3f s"); trackEdit();
				}

				Row::dragFloat("Speed##al", &l.playbackSpeed, 0.01f, -4.0f, 4.0f, "%.2f"); trackEdit();
				// The playhead's unit follows the source: seconds on a clip, a
				// normalised phase in [0, 1) on a blend space. Showing " s" on a
				// phase would be a lie in the one place an author checks it.
				const bool bsSource = l.source == AnimationLayerComponent::Layer::Source::BlendSpace;
				Row::dragFloat("Time##al", &l.playbackTime, 0.01f, 0.0f,
				               bsSource ? 1.0f : 999.0f,
				               bsSource ? "%.3f phase" : "%.3f s"); trackEdit();
				EditorWidgets::checkbox("Looping##al", &l.looping); trackEdit();
				ImGui::SameLine();
				EditorWidgets::checkbox("Playing##al", &l.playing); trackEdit();

				if (EditorWidgets::dangerSmallButton("Remove")) removeLayer = static_cast<int>(i);
				ImGui::PopID();
			}
			if (removeLayer >= 0)
			{
				if (undo) undo->snapshotNow();
				alc->layers.erase(alc->layers.begin() + removeLayer);
				// The cache is index-parallel to the layer list, so a removal
				// invalidates it wholesale rather than shifting it by hand.
				alc->masksDirty = true;
				trackEdit();
			}

			ImGui::Separator();
			if (EditorWidgets::button("Add Layer", ImVec2(120.0f, 0.0f)))
			{
				if (undo) undo->snapshotNow();
				AnimationLayerComponent::Layer l;
				l.name = "Layer " + std::to_string(alc->layers.size() + 1);
				alc->layers.push_back(std::move(l));
				alc->masksDirty = true;
				trackEdit();
			}
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<AnimationLayerComponent>(entity); }
	}

	// ── Inverse Kinematics ──────────────────────────────────────────────────
	// The correction laid over whatever the animators and the layers above ended
	// up with: feet onto the ground that is actually there, head onto the thing it
	// is looking at. One section for all three drivers, like Root Motion.
	if (auto* ik = registry.try_get<IkComponent>(entity))
	{
		if (componentHeader("Inverse Kinematics", true, removed))
		{
			EditorWidgets::WrapText wrap;   // joint names are authored free text

			int removeFoot = -1;
			for (size_t i = 0; i < ik->feet.size(); ++i)
			{
				auto& f = ik->feet[i];
				ImGui::PushID(static_cast<int>(i));
				EditorWidgets::subHeading(("Foot " + std::to_string(i + 1)).c_str());

				// The three names invalidate the resolution cache, so they set the
				// dirty flag rather than relying on it being noticed next frame.
				if (Row::inputText("Foot Joint##ik", &f.footJoint)) { ik->jointsDirty = true; }
				trackEdit();
				if (Row::inputText("Knee Joint##ik", &f.kneeJoint)) { ik->jointsDirty = true; }
				trackEdit();
				if (Row::inputText("Hip Joint##ik",  &f.hipJoint))  { ik->jointsDirty = true; }
				trackEdit();

				Row::sliderFloat("Foot Weight##ik", &f.weight, 0.0f, 1.0f, "%.2f"); trackEdit();
				Row::dragFloat("Trace Up##ik",   &f.traceUp,   0.01f, 0.0f, 5.0f, "%.2f m"); trackEdit();
				Row::dragFloat("Trace Down##ik", &f.traceDown, 0.01f, 0.0f, 5.0f, "%.2f m"); trackEdit();
				Row::dragFloat("Sole Offset##ik", &f.footHeightOffset, 0.005f, -0.5f, 0.5f, "%.3f m"); trackEdit();
				Row::dragFloat("Foot Interp Speed##ik", &f.interpSpeed, 0.1f, 0.0f, 60.0f, "%.1f"); trackEdit();
				EditorWidgets::checkbox("Align To Normal##ik", &f.alignToNormal); trackEdit();
				if (f.alignToNormal)
				{
					Row::dragFloat("Max Pitch##ik", &f.maxPitchDegrees, 0.5f, 0.0f, 90.0f, "%.0f°"); trackEdit();
					Row::dragFloat("Max Roll##ik",  &f.maxRollDegrees,  0.5f, 0.0f, 90.0f, "%.0f°"); trackEdit();
				}

				if (EditorWidgets::dangerSmallButton("Remove Foot")) removeFoot = static_cast<int>(i);
				ImGui::PopID();
			}
			if (removeFoot >= 0)
			{
				if (undo) undo->snapshotNow();
				ik->feet.erase(ik->feet.begin() + removeFoot);
				ik->jointsDirty = true;    // the cache is index-parallel to the list
				trackEdit();
			}

			ImGui::Separator();
			if (EditorWidgets::button("Add Foot", ImVec2(120.0f, 0.0f)))
			{
				if (undo) undo->snapshotNow();
				ik->feet.push_back(IkComponent::FootIk{});
				ik->jointsDirty = true;
				trackEdit();
			}

			EditorWidgets::checkbox("Adjust Pelvis", &ik->adjustPelvis); trackEdit();
			if (ik->adjustPelvis)
			{
				if (Row::inputText("Pelvis Joint", &ik->pelvisJoint)) { ik->jointsDirty = true; }
				trackEdit();
			}

			EditorWidgets::subHeading("Look At");
			auto& la = ik->lookAt;
			EditorWidgets::checkbox("Look At", &la.enabled); trackEdit();
			if (la.enabled)
			{
				// The chain is one line of comma-separated names rather than a
				// list of rows: it is one to three joints, always the same three
				// on a humanoid, and a row each with its own add and remove button
				// would be more chrome than content.
				std::string chainText;
				for (size_t i = 0; i < la.chain.size(); ++i)
				{ if (i) chainText += ", "; chainText += la.chain[i]; }
				if (Row::inputText("Look Chain", &chainText))
				{
					la.chain.clear();
					size_t start = 0;
					while (start <= chainText.size())
					{
						const size_t comma = chainText.find(',', start);
						std::string part = chainText.substr(
							start, comma == std::string::npos ? std::string::npos : comma - start);
						const size_t b = part.find_first_not_of(" \t");
						const size_t e2 = part.find_last_not_of(" \t");
						if (b != std::string::npos) la.chain.push_back(part.substr(b, e2 - b + 1));
						if (comma == std::string::npos) break;
						start = comma + 1;
					}
					ik->jointsDirty = true;
					trackEdit();
				}

				// Same shape as the chain, and the same reason. Missing entries
				// count as 1, so an empty box splits the turn evenly.
				std::string weightText;
				for (size_t i = 0; i < la.chainWeights.size(); ++i)
				{
					if (i) weightText += ", ";
					char buf[32];
					std::snprintf(buf, sizeof(buf), "%.2f", la.chainWeights[i]);
					weightText += buf;
				}
				if (Row::inputText("Chain Weights", &weightText))
				{
					la.chainWeights.clear();
					size_t start = 0;
					while (start <= weightText.size())
					{
						const size_t comma = weightText.find(',', start);
						const std::string part = weightText.substr(
							start, comma == std::string::npos ? std::string::npos : comma - start);
						try { la.chainWeights.push_back(std::stof(part)); } catch (...) {}
						if (comma == std::string::npos) break;
						start = comma + 1;
					}
					trackEdit();
				}

				// "(world point)" is not "no target" — it is the other kind of
				// target, and the field below it is then the one that matters.
				{
					std::vector<const char*> names{ "(world point)" };
					std::vector<HE::UUID>    ids{ HE::UUID{} };
					int current = 0;
					for (auto [e, name] : registry.view<NameComponent>().each())
					{
						if (e == entity || e == world.rootEntity()) continue;
						if (!registry.all_of<TransformComponent>(e))  continue;
						const HE::UUID id = world.entityId(e);
						if (id == HE::UUID{}) continue;
						if (id == la.targetEntityId) current = static_cast<int>(ids.size());
						names.push_back(name.name.c_str());
						ids.push_back(id);
					}
					if (Row::combo("Look Target", &current, names.data(), static_cast<int>(names.size())))
					{ la.targetEntityId = ids[static_cast<size_t>(current)]; trackEdit(); }
				}
				if (la.targetEntityId == HE::UUID{})
				{
					Row::dragFloat3("Target Point", &la.targetWorld.x, 0.05f, -10000.0f, 10000.0f);
					trackEdit();
				}

				Row::dragFloat3("Head Forward", &la.forwardLocal.x, 0.05f, -1.0f, 1.0f); trackEdit();
				Row::sliderFloat("Look Weight", &la.weight, 0.0f, 1.0f, "%.2f"); trackEdit();
				Row::dragFloat("Max Yaw",   &la.maxYawDegrees,   0.5f, 0.0f, 180.0f, "%.0f°"); trackEdit();
				// "Look Max Pitch" and not "Max Pitch": the label IS the help key,
				// and a second "Max Pitch" under this component would hand the
				// look-at row the foot's tooltip about tipping a toe.
				Row::dragFloat("Look Max Pitch", &la.maxPitchDegrees, 0.5f, 0.0f, 90.0f, "%.0f°"); trackEdit();
				Row::dragFloat("Look Interp Speed", &la.interpSpeed, 0.1f, 0.0f, 60.0f, "%.1f"); trackEdit();
			}
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<IkComponent>(entity); }
	}

	// ── Property Animator ───────────────────────────────────────────────────
	if (auto* pa = registry.try_get<PropertyAnimatorComponent>(entity))
	{
		if (componentHeader("Property Animator", true, removed))
		{
			EditorWidgets::WrapText wrap;
			// Clip drag-drop slot
			EditorWidgets::assetDropSlot(ctx, "Clip", pa->clipId,
				HE::AssetType::PropertyAnimClip, "pac");
			const PropertyAnimClipAsset* cur = (pa->clipId != HE::UUID{} && ctx.contentManager)
				? ctx.contentManager->getPropertyAnimClip(pa->clipId) : nullptr;

			Row::dragFloat("Speed##pa",  &pa->playbackSpeed, 0.01f, -4.0f, 4.0f, "%.2f"); trackEdit();
			Row::dragFloat("Time##pa",   &pa->playbackTime,  0.01f,  0.0f, 999.0f, "%.3f s"); trackEdit();
			EditorWidgets::checkbox("Looping##pa", &pa->looping); trackEdit();
			ImGui::SameLine();
			EditorWidgets::checkbox("Playing##pa", &pa->playing); trackEdit();

			if (cur)
			{
				ImGui::Separator();
				ImGui::Text("Duration: %.2f s | Channels: %zu", cur->duration, cur->channels.size());
			}
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<PropertyAnimatorComponent>(entity); }
	}

	// ── Sequence Player ─────────────────────────────────────────────────────
	// Only the authored half is editable. The playhead is session state
	// (SequencePlayerComponent.h): it is shown during play, never saved.
	if (auto* sp = registry.try_get<SequencePlayerComponent>(entity))
	{
		if (componentHeader("Sequence Player", true, removed))
		{
			EditorWidgets::WrapText wrap;
			EditorWidgets::assetDropSlot(ctx, "Sequence", sp->sequenceId,
				HE::AssetType::Sequence, "seqp");
			const SequenceAsset* seq = (sp->sequenceId != HE::UUID{} && ctx.contentManager)
				? ctx.contentManager->getSequence(sp->sequenceId) : nullptr;

			EditorWidgets::checkbox("Autoplay##seqp", &sp->autoplay); trackEdit();
			ImGui::SameLine();
			EditorWidgets::checkbox("Loop##seqp", &sp->loop); trackEdit();
			Row::dragFloat("Play Rate##seqp", &sp->playRate, 0.01f, -4.0f, 4.0f, "%.2f"); trackEdit();

			// How the view goes back to gameplay, and whether the player can move
			// meanwhile. Per player, not in the asset (SequencePlayerComponent.h).
			Row::dragFloat("Blend Out##seqp", &sp->blendOutSeconds, 0.01f, 0.0f, 10.0f, "%.2f s"); trackEdit();
			static const char* kCurves[] = { "Linear", "Smooth Step", "Ease Out" };
			int curve = static_cast<int>(sp->blendOutCurve);
			if (Row::combo("Blend Out Curve##seqp", &curve, kCurves, IM_ARRAYSIZE(kCurves)))
			{ sp->blendOutCurve = static_cast<HE::BlendCurve>(curve); trackEdit(); }
			EditorWidgets::checkbox("Lock Player Input##seqp", &sp->lockPlayerInput); trackEdit();

			if (seq)
			{
				ImGui::Separator();
				ImGui::Text("Duration: %.2f s | Tracks: %zu | Actors: %zu",
				            seq->duration, seq->tracks.size(), seq->bindings.size());
				if (sp->started)
					ImGui::Text("%s at %.2f s%s", sp->playing ? (sp->paused ? "Paused" : "Playing") : "Stopped",
					            sp->time, sp->cameraOwned ? " | holds the camera" : "");
			}
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<SequencePlayerComponent>(entity); }
	}

	// ── NavMesh ─────────────────────────────────────────────────────────────
	if (auto* nmc = registry.try_get<NavMeshComponent>(entity))
	{
		if (componentHeader("Nav Mesh", true, removed))
		{
			EditorWidgets::WrapText wrap;
			Row::dragFloat("Cell Size##nm",       &nmc->config.cellSize,      0.01f, 0.05f, 2.0f,   "%.2f"); trackEdit();
			Row::dragFloat("Cell Height##nm",     &nmc->config.cellHeight,    0.01f, 0.05f, 2.0f,   "%.2f"); trackEdit();
			Row::dragFloat("Walk Height##nm",     &nmc->config.walkableHeight,0.1f,  0.5f,  5.0f,   "%.2f"); trackEdit();
			Row::dragFloat("Walk Climb##nm",      &nmc->config.walkableClimb, 0.1f,  0.0f,  2.0f,   "%.2f"); trackEdit();
			Row::dragFloat("Walk Radius##nm",     &nmc->config.walkableRadius,0.05f, 0.0f,  2.0f,   "%.2f"); trackEdit();
			Row::dragFloat("Max Slope##nm",       &nmc->config.maxSlope,      1.0f,  0.0f,  90.0f,  "%.1f°"); trackEdit();
			ImGui::Separator();
			ImGui::Text("Geometry: %zu verts  %zu tris",
				nmc->geometry.verts.size() / 3,
				nmc->geometry.tris.size()  / 3);
			const bool baked = (bool)nmc->navMesh;
			ImGui::Text("NavMesh: %s", baked ? "baked" : "not baked");
			if (ImGui::Button("Bake##nm"))
			{
				if (undo) undo->snapshotNow();
				// Collect FIRST. The component's geometry is a cache of the scene's
				// static meshes and nothing but the serializer ever filled it, so
				// this button used to rebuild from whatever the last load restored
				// — in a freshly authored scene, nothing at all.
				if (ctx.contentManager)
					NavigationSystem::collectStaticGeometry(world, *ctx.contentManager,
					                                        nmc->geometry);
				NavigationSystem::bake(*nmc);
			}
			if (ImGui::IsItemHovered())
				ImGui::SetTooltip("Collects every visible static mesh in the scene — terrain "
				                  "included — and rebuilds the NavMesh from it. Moving bodies, "
				                  "characters and triggers are left out.");
			ImGui::SameLine();
			EditorWidgets::checkbox("Show NavMesh##nm", &nmc->showDebugMesh);
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<NavMeshComponent>(entity); }
	}

	// ── NavAgent ────────────────────────────────────────────────────────────
	if (auto* na = registry.try_get<NavAgentComponent>(entity))
	{
		if (componentHeader("Nav Agent", true, removed))
		{
			EditorWidgets::WrapText wrap;
			Row::dragFloat3("Target##na",     glm::value_ptr(na->targetPos), 0.1f); trackEdit();
			Row::dragFloat("Speed##na",       &na->speed,        0.1f, 0.0f, 20.0f, "%.1f m/s"); trackEdit();
			Row::dragFloat("Stop Dist##na",   &na->stoppingDist, 0.01f,0.0f, 2.0f,  "%.2f m"); trackEdit();
			// Authored, unlike everything below the separator: the packaged game
			// has no Go button, so this is what starts an agent there.
			EditorWidgets::checkbox("Auto Start##na", &na->autoStart); trackEdit();
			ImGui::Separator();
			ImGui::Text("Path: %zu pts  idx=%zu  %s",
				na->path.size(), na->pathIdx,
				na->moving ? "MOVING" : "stopped");
			if (ImGui::Button("Go##na"))
			{ na->hasPath = false; na->moving = true; }
			ImGui::SameLine();
			if (ImGui::Button("Stop##na"))
			{ na->moving = false; na->hasPath = false; }
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<NavAgentComponent>(entity); }
	}

	// ── Material ────────────────────────────────────────────────────────────
	if (auto* m = registry.try_get<MaterialComponent>(entity))
	{
		if (componentHeader("Material", true, removed))
		{
			// The worst offender in this panel: the assigned material's full
			// content path is printed below, and "Materials/Environment/Rock/
			// WetGranite.hasset" is longer than this dock has ever been.
			EditorWidgets::WrapText wrap;
			// ── Material asset slot — drop a material .hasset here ────────────
			// Assigning also drops the renderer's cached pipeline for the NEW
			// material; clearing only needs the component re-resolved.
			if (const EditorWidgets::SlotAction act = EditorWidgets::assetDropSlot(
					ctx, "Asset", m->materialAssetId, HE::AssetType::Material, "matslot",
					"(none — drop a material here)", "material", /*showClear=*/true);
				act != EditorWidgets::SlotAction::None)
			{
				m->dirty = true;
				if (act == EditorWidgets::SlotAction::Assigned && ctx.renderer)
					ctx.renderer->InvalidateMaterial(m->materialAssetId);
			}

			// ── Per-slot overrides ───────────────────────────────────────────
			// One picker per material slot of the entity's mesh — LOD 0's table
			// when there are LOD levels, since that is what slotOverrides index
			// (HE::lodSlotMap routes the other levels onto it). Only shown for a
			// mesh that HAS more than one slot: a one-slot mesh is the Asset
			// slot above. The table is a copy: the picker may load, and a load
			// moves every mesh pointer (ContentManager.h).
			{
				std::vector<MeshSection> slots;
				if (ctx.contentManager)
				{
					HE::UUID meshId;
					if (const auto* lod = registry.try_get<LODComponent>(entity);
					    lod && !lod->levels.empty())
						meshId = lod->levels[0].meshId;
					if (meshId == HE::UUID{})
						if (const auto* mesh = registry.try_get<MeshComponent>(entity))
							meshId = mesh->meshAssetId;
					if (const StaticMeshAsset* sm = ctx.contentManager->getStaticMesh(meshId))
						slots = HE::meshSectionsOf(*sm);
					else if (const auto* sk = registry.try_get<SkeletalMeshComponent>(entity))
						if (const SkeletalMeshAsset* sa = ctx.contentManager->getSkeletalMesh(sk->meshAssetId))
							slots = HE::meshSectionsOf(*sa);
				}
				if (slots.size() > 1)
				{
					EditorWidgets::subHeading("Slot Overrides");
					for (size_t i = 0; i < slots.size(); ++i)
					{
						// What the slot draws when left empty: its own material,
						// or the Asset above once one is set.
						std::string emptyText = "(mesh's own)";
						if (m->materialAssetId != HE::UUID{})
							emptyText = "(the Asset above)";
						else if (!slots[i].materialPath.empty())
						{
							const std::string& p = slots[i].materialPath;
							const size_t slash = p.find_last_of('/');
							emptyText = "(mesh: " + p.substr(slash == std::string::npos ? 0 : slash + 1) + ")";
						}
						char label[24], idSuffix[24];
						std::snprintf(label, sizeof(label), "Slot %zu", i);
						std::snprintf(idSuffix, sizeof(idSuffix), "slotov%zu", i);
						HE::UUID target = m->slotOverride(static_cast<int32_t>(i));
						const EditorWidgets::SlotAction act = EditorWidgets::assetDropSlot(
							ctx, label, target, HE::AssetType::Material, idSuffix,
							emptyText.c_str(), "material", /*showClear=*/true);
						EditorWidgets::helpForKey("Material/Slot Overrides");
						if (act == EditorWidgets::SlotAction::None) continue;
						// Assigned → the picked id; Cleared → null. The list only
						// grows to the slot touched; the serializer trims nulls.
						if (m->slotOverrides.size() <= i) m->slotOverrides.resize(i + 1);
						m->slotOverrides[i] = act == EditorWidgets::SlotAction::Cleared ? HE::UUID{} : target;
						m->dirty = true;
						if (act == EditorWidgets::SlotAction::Assigned && ctx.renderer)
							ctx.renderer->InvalidateMaterial(target);
					}
				}
			}

			// ── Editable slots of the assigned material ──────────────────────
			MaterialAsset* mat = (m->materialAssetId == HE::UUID{} || !ctx.contentManager)
				? nullptr : ctx.contentManager->getMaterialMutable(m->materialAssetId);
			if (mat)
			{
				ImGui::Separator();
				ImGui::TextDisabled("%s", mat->path.c_str());

				// Shader path
				char sbuf[260];
				std::strncpy(sbuf, mat->shaderPath.c_str(), sizeof(sbuf) - 1);
				sbuf[sizeof(sbuf) - 1] = '\0';
				if (Row::inputText("Shader", sbuf, sizeof(sbuf)))
					mat->shaderPath = sbuf;

				// Surface (PBR scalars) — applied live (the renderer reads them
				// from the shared MaterialAsset each frame); "Save Material" persists.
				EditorWidgets::subHeading("Surface");
				Row::colorEdit3("Base Color", mat->baseColor);
				Row::sliderFloat("Metallic",  &mat->metallic,  0.0f, 1.0f, "%.2f");
				Row::sliderFloat("Roughness", &mat->roughness, 0.0f, 1.0f, "%.2f");
				// Opacity < 1 routes the object into the sorted, alpha-blended
				// transparency pass.
				Row::sliderFloat("Opacity",   &mat->opacity,   0.0f, 1.0f, "%.2f");

				// Texture slots — editable text + per-slot drop target + remove.
				ImGui::TextUnformatted("Textures");
				int removeSlot = -1;
				for (size_t i = 0; i < mat->texturePaths.size(); ++i)
				{
					ImGui::PushID(static_cast<int>(i));
					char tbuf[260];
					std::strncpy(tbuf, mat->texturePaths[i].c_str(), sizeof(tbuf) - 1);
					tbuf[sizeof(tbuf) - 1] = '\0';
					ImGui::SetNextItemWidth(-30.0f);
					if (ImGui::InputText("##tex", tbuf, sizeof(tbuf)))
						mat->texturePaths[i] = tbuf;
					if (ImGui::IsItemDeactivatedAfterEdit() && ctx.renderer)
						ctx.renderer->InvalidateMaterial(m->materialAssetId);
					// Path-valued slot (the target is a string, not a UUID), so only the
					// drop RESOLUTION is shared — assetDropSlot draws a UUID slot and does
					// not fit here. Going through acceptAssetDrop also adds the asset-type
					// check this copy never had: it used to write ANY dropped asset path
					// (a mesh, an audio clip, a scene) into a texture slot, silently.
					if (const EditorWidgets::AssetDrop drop =
							EditorWidgets::acceptAssetDrop(ctx, HE::AssetType::Texture, "texture"))
					{
						mat->texturePaths[i] = drop.relPath;
						if (ctx.renderer) ctx.renderer->InvalidateMaterial(m->materialAssetId);
					}
					ImGui::SameLine();
					if (EditorWidgets::dangerSmallButton("\xc3\x97")) removeSlot = static_cast<int>(i);
					ImGui::PopID();
				}
				if (removeSlot >= 0)
				{
					mat->texturePaths.erase(mat->texturePaths.begin() + removeSlot);
					if (ctx.renderer) ctx.renderer->InvalidateMaterial(m->materialAssetId);
				}
				if (ImGui::SmallButton("+ Texture Slot"))
					mat->texturePaths.emplace_back();

				// ── Node-graph parameters (per-ENTITY override) ──────────────────
				// Live-tweak this entity's exposed material parameters without opening
				// the material editor. Values write to MaterialComponent::paramOverrides
				// (this entity only) — the shared material asset is untouched. The
				// extractor merges them onto the material's defaults each frame.
				if (!mat->graphParamNames.empty())
				{
					EditorWidgets::subHeading("Material Parameters (this entity)");
					// Index of the override for `nm`, or -1. Index-based (never a pointer
					// into the vector) so a push_back/erase this frame can't dangle.
					auto overrideIndex = [&](const std::string& nm) -> int {
						for (size_t j = 0; j < m->paramOverrides.size(); ++j)
							if (m->paramOverrides[j].name == nm) return (int)j;
						return -1;
					};
					int resetIndex = -1; // deferred erase until after the loop
					for (size_t i = 0; i < mat->graphParamNames.size(); ++i)
					{
						const std::string nm = mat->graphParamNames[i]; // copy — vector may move
						const HE::MatParamKind kind = (i < mat->graphParamTypes.size())
							? static_cast<HE::MatParamKind>(mat->graphParamTypes[i])
							: HE::MatParamKind::Float;
						const int ovi = overrideIndex(nm);
						// Working value: the override if present, else the material default.
						float val[4] = { 0, 0, 0, 0 };
						if (ovi >= 0) { for (int k = 0; k < 4; ++k) val[k] = m->paramOverrides[ovi].value[k]; }
						else if (i * 4 + 3 < mat->shaderParamData.size())
							for (int k = 0; k < 4; ++k) val[k] = mat->shaderParamData[i * 4 + k];

						ImGui::PushID(static_cast<int>(i));
						bool edited = false;
						const char* label = nm.empty() ? "param" : nm.c_str();
						// The graph's tooltip for this parameter, and for a vector
						// the name of each component under its field: four bare
						// numbers called "Foam" say nothing about which is which.
						const std::string* tip = (i < mat->graphParamTooltips.size() &&
						                          !mat->graphParamTooltips[i].empty())
							? &mat->graphParamTooltips[i] : nullptr;
						const int fields = visibleComponents(tip, kind == HE::MatParamKind::Vec4 ? 4 : 2);
						switch (kind)
						{
							// 0..255 like Base Color above, so one panel has one colour format.
							case HE::MatParamKind::Color:
								edited = Row::colorEdit3(label, val); break;
							case HE::MatParamKind::Vec2:
							case HE::MatParamKind::Vec4:
								edited = paramDragN(label, val, fields); break;
							case HE::MatParamKind::Bool:
							{
								bool b = val[0] > 0.5f;
								if (EditorWidgets::checkbox(label, &b)) { val[0] = b ? 1.0f : 0.0f; edited = true; }
								break;
							}
							default: // Float
								edited = Row::dragFloat(label, val, 0.01f); break;
						}
						if (tip && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
						{
							ImGui::BeginTooltip();
							ImGui::PushTextWrapPos(ImGui::GetFontSize() * 22.0f);
							ImGui::TextUnformatted(tip->c_str());
							ImGui::PopTextWrapPos();
							ImGui::EndTooltip();
						}
						if (tip && (kind == HE::MatParamKind::Vec4 || kind == HE::MatParamKind::Vec2))
							componentCaptions(*tip, fields);
						if (edited)
						{
							int w = ovi;
							if (w < 0) { MaterialParamOverride ov; ov.name = nm; m->paramOverrides.push_back(ov); w = (int)m->paramOverrides.size() - 1; }
							for (int k = 0; k < 4; ++k) m->paramOverrides[w].value[k] = val[k];
							m->dirty = true;
						}
						// Below the control, not beside it: the control now spans the
						// panel, so a SameLine button would sit off the right edge.
						if (ovi >= 0 && ImGui::SmallButton("Reset to material default"))
							resetIndex = ovi;
						ImGui::PopID();
					}
					if (resetIndex >= 0 && resetIndex < (int)m->paramOverrides.size())
					{
						m->paramOverrides.erase(m->paramOverrides.begin() + resetIndex);
						m->dirty = true;
					}
					if (!m->paramOverrides.empty())
						hint("%zu override(s) on this entity.", m->paramOverrides.size());
				}

				// Deliberately NO shader code here. customShaderFragGlsl is what
				// the material GRAPH generates — a hand-edit box on the entity was
				// a leftover from before the graph existed, and anything typed
				// into it was silently overwritten by the next regenerate. The
				// shader is read in the Material Editor's Shader Code view and
				// authored as nodes; the Details panel stays at the surface
				// parameters an entity actually owns.

				ImGui::Spacing();
				// Built-in defaults (DefaultMaterial / DefaultTerrainMaterial) are
				// virtual "mem://" assets with no file behind them AND a fixed UUID
				// that initDefaultAssets() re-seeds from hardcoded values on every
				// start. Saving one in place therefore cannot survive a restart —
				// that is why a recoloured Landscape came back grey. So for those,
				// Save writes a NEW project material (fresh UUID + real path under
				// Content/Materials) and re-points this entity at it; from then on
				// it round-trips like any other asset.
				const bool isBuiltIn = mat->path.rfind("mem://", 0) == 0;
				if (ImGui::Button(isBuiltIn ? "Save as Project Material" : "Save Material"))
				{
					if (isBuiltIn)
					{
						MaterialAsset copy = *mat;
						copy.id = HE::UUID{};                  // saveAsset mints a fresh one
						// Unique "<Name>.hasset" under Content/Materials.
						std::string base = mat->name.empty() ? std::string("Material") : mat->name;
						if (base.rfind("Default", 0) == 0) base = base.substr(7); // DefaultTerrainMaterial → TerrainMaterial
						const std::string dir = ctx.contentManager->contentRoot() + "/Materials";
						std::error_code mkec; std::filesystem::create_directories(dir, mkec);
						std::string name = base;
						for (int n = 1; std::filesystem::exists(dir + "/" + name + ".hasset"); ++n)
							name = base + std::to_string(n);
						copy.name = name;
						copy.path = "Materials/" + name + ".hasset";

						const HE::UUID newId = ctx.contentManager->registerMaterial(std::move(copy));
						MaterialAsset* saved = ctx.contentManager->getMaterialMutable(newId);
						const bool ok = saved && ctx.contentManager->saveAsset(*saved);
						if (ok)
						{
							if (undo) undo->snapshotNow();
							m->materialAssetId = newId;   // this entity now owns a real asset
							m->dirty = true;
							ctx.contentRefreshPending = true;
							if (ctx.renderer) ctx.renderer->InvalidateMaterial(newId);
						}
						Logger::LogTo(HE::Log::Cat::Editor, ok ? Logger::LogLevel::Info : Logger::LogLevel::Error,
							("Editor: " + std::string(ok ? "saved built-in material as project asset "
							                             : "failed to save built-in material as ")
							 + (saved ? saved->path : std::string())).c_str());
					}
					else
					{
						const bool ok = ctx.contentManager->saveAsset(*mat);
						if (ok && ctx.renderer) ctx.renderer->InvalidateMaterial(m->materialAssetId);
						Logger::LogTo(HE::Log::Cat::Editor, ok ? Logger::LogLevel::Info : Logger::LogLevel::Error,
							("Editor: " + std::string(ok ? "saved" : "failed to save")
							 + " material '" + mat->name + "'").c_str());
					}
				}
				hint(isBuiltIn
					? "Engine default — Save makes a project copy."
					: "Edits apply live; Save writes them to disk.");
			}
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<MaterialComponent>(entity); }
	}

	// ── Camera ──────────────────────────────────────────────────────────────
	if (auto* c = registry.try_get<CameraComponent>(entity))
	{
		if (componentHeader("Camera", true, removed))
		{
			Row::dragFloat("FOV",        &c->fovDegrees, 0.5f, 1.0f, 179.0f); trackEdit();
			Row::dragFloat("Near Plane", &c->nearPlane,  0.01f, 0.001f, 100.0f); trackEdit();
			Row::dragFloat("Far Plane",  &c->farPlane,   1.0f,  0.1f, 100000.0f); trackEdit();
			EditorWidgets::checkbox("Main Camera", &c->isMain); trackEdit();
			EditorWidgets::checkbox("Orthographic", &c->orthographic); trackEdit();
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<CameraComponent>(entity); }
	}

	// ── Movement ────────────────────────────────────────────────────────────
	if (auto* mv = registry.try_get<MovementComponent>(entity))
	{
		if (componentHeader("Movement", true, removed))
		{
			Row::dragFloat("Max Speed", &mv->maxSpeed, 0.1f, 0.0f, 100.0f); trackEdit();
			// Above Orient To Movement on purpose: the two are constantly
			// mistaken for one another, and this is the one that decides WHERE
			// forward is. Reading them in this order is the explanation.
			{
				static const char* kSpaces[] = { "World", "Camera" };
				int space = static_cast<int>(mv->moveSpace);
				if (Row::combo("Move Direction Is", &space, kSpaces, 2))
					mv->moveSpace = static_cast<MovementComponent::Space>(space);
				trackEdit();
			}
			EditorWidgets::checkbox("Orient To Movement", &mv->orientToMovement); trackEdit();
			if (mv->orientToMovement)
			{
				Row::dragFloat("Turn Rate", &mv->turnRate, 5.0f, 0.0f, 3600.0f, "%.0f\xc2\xb0/s");
				trackEdit();
			}
			// Speed and grounded are deliberately absent: they are not stored
			// here. They come off the character controller when asked, so there
			// is never a second copy to disagree with it.
			if (!registry.all_of<CharacterControllerComponent>(entity))
				ImGui::TextDisabled("%s", "No Character Controller — nothing to move.");
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<MovementComponent>(entity); }
	}

	// ── Camera Rig ──────────────────────────────────────────────────────────
	if (auto* rig = registry.try_get<CameraRigComponent>(entity))
	{
		if (componentHeader("Camera Rig", true, removed))
		{
			// ── Why the rig might be doing nothing ───────────────────────────
			// A rig that cannot run writes no transform at all, and the view
			// then sits at the entity's raw position — which reads as "the
			// camera is stuck inside something" and sends people tuning arm
			// length and collision, neither of which is even being read. Both
			// causes are visible from here, so say them.
			if (!registry.all_of<CameraComponent>(entity))
				ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.2f, 1.0f), "%s",
					"Not driving: this entity has no Camera component.\n"
					"A rig aims a camera — add one, or put the rig on your camera.");
			else if (!(rig->target == HE::UUID{}) &&
			         world.findByEntityId(rig->target) == entt::null)
				ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.2f, 1.0f), "%s",
					"Not driving: the target entity no longer exists.");
			else if (rig->target == HE::UUID{})
				// Whether a PlayerCharacter class exists is not something the
				// editor can answer cheaply (they are assets the PlayerHost
				// discovers at play), so state the condition instead of guessing.
				ImGui::TextDisabled("%s",
					"Follows the possessed player. Without a PlayerCharacter class\n"
					"there is nothing to follow and the rig stays idle — pick an\n"
					"entity below to try it out.");

			static const char* kRigModes[] = { "First Person", "Third Person" };
			int mode = static_cast<int>(rig->mode);
			if (Row::combo("Mode", &mode, kRigModes, 2))
			{
				rig->mode = static_cast<CameraRigComponent::Mode>(mode);
				// Switching to first person also couples the rotation. A head
				// that does not turn with the mouse is nobody's idea of first
				// person, and "add rig, pick First Person" is the very first
				// thing anyone does — it should not need a second setting to
				// stop feeling broken. Still just a default: flip it back and it
				// stays flipped, because only the combo above writes it.
				if (rig->mode == CameraRigComponent::Mode::FirstPerson)
					rig->targetYaw = CameraRigComponent::TargetYaw::Follow;
				trackEdit();
			}

			// Target picker. "None" is not "no target" — it follows whichever
			// player character the PlayerHost possesses, which is what a normal
			// project wants and what saves every scene an explicit assignment.
			{
				std::vector<const char*> names{ "Player (possessed)" };
				std::vector<HE::UUID>    ids{ HE::UUID{} };
				int current = 0;
				for (auto [e, name] : registry.view<NameComponent>().each())
				{
					if (e == entity || e == world.rootEntity()) continue;
					if (!registry.all_of<TransformComponent>(e))  continue;
					const HE::UUID id = world.entityId(e);
					if (id == HE::UUID{}) continue;
					if (id == rig->target) current = static_cast<int>(ids.size());
					names.push_back(name.name.c_str());
					ids.push_back(id);
				}
				if (Row::combo("Target", &current, names.data(), static_cast<int>(names.size())))
				{ rig->target = ids[static_cast<size_t>(current)]; trackEdit(); }
			}

			Row::dragFloat3("Pivot Offset", &rig->pivotOffset.x, 0.05f, -50.0f, 50.0f); trackEdit();

			if (rig->mode == CameraRigComponent::Mode::ThirdPerson)
			{
				Row::dragFloat3("Arm Offset", &rig->armOffset.x, 0.05f, -20.0f, 20.0f); trackEdit();
				Row::dragFloat("Arm Length", &rig->armLength, 0.05f, 0.0f, 100.0f); trackEdit();
				EditorWidgets::checkbox("Collide With World", &rig->collision); trackEdit();
				if (rig->collision)
				{
					// The radius IS the clearance the camera keeps from surfaces,
					// so it is worth saying so rather than leaving a bare number.
					Row::dragFloat("Camera Radius", &rig->collisionRadius, 0.01f, 0.02f, 2.0f, "%.2f");
					trackEdit();
					if (ImGui::IsItemHovered())
						ImGui::SetTooltip("How far the camera stays clear of walls.");
				}
			}
			else
			{
				EditorWidgets::checkbox("Hide Target Mesh", &rig->hideTargetMesh); trackEdit();
			}

			// Rotation coupling. Free lets the character turn on its own; Follow
			// makes it face where the camera looks, which is what allows strafing
			// and backing up.
			static const char* kTargetYaw[] = { "Free", "Follow Camera", "Follow Smoothed" };
			int yawMode = static_cast<int>(rig->targetYaw);
			if (Row::combo("Target Rotation", &yawMode, kTargetYaw, 3))
			{ rig->targetYaw = static_cast<CameraRigComponent::TargetYaw>(yawMode); trackEdit(); }
			// Only Follow Smoothed reads it: Free leaves the target's rotation
			// alone and Follow sets it outright, so showing the rate there would
			// be a knob that does nothing.
			if (rig->targetYaw == CameraRigComponent::TargetYaw::FollowSmoothed)
			{
				Row::dragFloat("Turn Rate", &rig->targetTurnRate, 5.0f, 0.0f, 3600.0f, "%.0f \xc2\xb0/s");
				trackEdit();
			}

			Row::dragFloat("Sensitivity", &rig->sensitivity, 0.005f, 0.005f, 2.0f, "%.3f"); trackEdit();
			// Separate knob on purpose: mouse is degrees per PIXEL, the stick
			// is degrees per SECOND at full deflection — one number cannot be
			// right for both units.
			Row::dragFloat("Stick Sensitivity", &rig->stickSensitivity, 1.0f, 10.0f, 720.0f, "%.0f \xc2\xb0/s"); trackEdit();
			EditorWidgets::checkbox("Invert Stick Y", &rig->stickInvertY); trackEdit();
			Row::dragFloat("Yaw",         &rig->yaw,   0.5f, -180.0f, 180.0f, "%.1f"); trackEdit();
			Row::dragFloat("Pitch",       &rig->pitch, 0.5f, rig->pitchMin, rig->pitchMax, "%.1f"); trackEdit();
			Row::dragFloat("Pitch Min",   &rig->pitchMin, 0.5f, -89.0f, 0.0f, "%.1f"); trackEdit();
			Row::dragFloat("Pitch Max",   &rig->pitchMax, 0.5f, 0.0f, 89.0f, "%.1f"); trackEdit();

			// ── Lag ──────────────────────────────────────────────────────────
			// Only the KNOBS live here. The smoothed pose behind them is play
			// state, is not saved, and has nothing an author could set.
			EditorWidgets::subHeading("Lag");
			EditorWidgets::checkbox("Camera Lag", &rig->lag.enabled); trackEdit();
			if (rig->lag.enabled)
			{
				Row::dragFloat("Position Catch-Up", &rig->lag.positionSpeed, 0.1f, 0.5f, 50.0f, "%.1f");
				trackEdit();
				// Third person only: rotation lag moves the BOOM, and a boom of
				// length 0 has no direction to trail.
				if (rig->mode == CameraRigComponent::Mode::ThirdPerson)
				{
					Row::dragFloat("Rotation Catch-Up", &rig->lag.rotationSpeed, 0.1f, 0.5f, 50.0f, "%.1f");
					trackEdit();
				}
				Row::dragFloat("Max Trail", &rig->lag.maxDistance, 0.05f, 0.0f, 20.0f, "%.2f m");
				trackEdit();
				Row::dragFloat("Snap Distance", &rig->lag.snapDistance, 0.1f, 0.0f, 100.0f, "%.2f m");
				trackEdit();
			}
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<CameraRigComponent>(entity); }
	}

	// ── Light ───────────────────────────────────────────────────────────────
	if (auto* l = registry.try_get<LightComponent>(entity))
	{
		if (componentHeader("Light", true, removed))
		{
			static const char* kLightTypes[] = { "Directional", "Point", "Spot" };
			int type = static_cast<int>(l->type);
			if (Row::combo("Type", &type, kLightTypes, 3))
			{
				if (undo) undo->snapshotNow();
				l->type = static_cast<LightType>(type);
			}
			Row::colorEdit3("Color",    &l->color.x); trackEdit();
			Row::dragFloat("Intensity", &l->intensity, 0.05f, 0.0f, 1000.0f); trackEdit();
			if (l->type != LightType::Directional)
				Row::dragFloat("Range", &l->range, 0.1f, 0.0f, 10000.0f); trackEdit();
			if (l->type == LightType::Spot)
				Row::dragFloat("Spot Angle", &l->spotAngle, 0.5f, 1.0f, 179.0f); trackEdit();
			if (l->type != LightType::Directional)
			{
				Row::dragFloat("Cull Distance", &l->cullDistance, 0.5f, 0.0f, 100000.0f); trackEdit();
				hint("Deactivate this light beyond this camera distance (0 = never).");
			}
			EditorWidgets::checkbox("Visible##light",      &l->visible);     trackEdit();
			EditorWidgets::checkbox("Casts Shadow##light", &l->castsShadow); trackEdit();
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<LightComponent>(entity); }
	}

	// ── Decal ───────────────────────────────────────────────────────────────
	if (auto* d = registry.try_get<DecalComponent>(entity))
	{
		if (componentHeader("Decal", true, removed))
		{
			Row::colorEdit4("Color##decal", &d->color.x); trackEdit();
			EditorWidgets::assetDropSlot(ctx, "Texture", d->textureId, HE::AssetType::Texture,
			                             "decaltex", "(none — drop a texture here)", "texture", true);
				hint("Projects along the entity's local Y through its scaled box. "
				     "Renders in the Deferred path (Metal).");
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<DecalComponent>(entity); }
	}

	// ── Rope ────────────────────────────────────────────────────────────────
	// A rope is authored here and nowhere else: the control points, the profile
	// threaded onto them, and optionally the two entities its ends follow. The
	// geometry is rebuilt by RopeTrailSystem the moment any of these changes —
	// nothing in this section has to ask for it, because the system hashes what
	// it built and compares.
	if (auto* rope = registry.try_get<RopeComponent>(entity))
	{
		if (componentHeader("Rope", true, removed))
		{
			EditorWidgets::checkbox("Visible##rope", &rope->visible); trackEdit();

			static const char* kRopeShapes[] = { "Tube", "Ribbon" };
			int shape = static_cast<int>(rope->shape);
			if (Row::combo("Shape##rope", &shape, kRopeShapes, 2))
			{
				if (undo) undo->snapshotNow();
				rope->shape = static_cast<RopeShape>(shape);
			}
			Row::dragFloat("Radius##rope", &rope->radius, 0.005f, 0.001f, 10.0f, "%.3f m");
			trackEdit();
			if (rope->shape == RopeShape::Tube)
			{
				Row::dragInt("Radial Segments", &rope->radialSegments, 1.0f, 3, 64); trackEdit();
			}
			else
			{
				EditorWidgets::checkbox("Two Sided", &rope->twoSidedGeometry); trackEdit();
			}
			Row::dragInt("Samples Per Span", &rope->samplesPerSpan, 1.0f, 1, 64); trackEdit();
			Row::dragFloat("Sag", &rope->sag, 0.01f, 0.0f, 100.0f, "%.2f m"); trackEdit();
			Row::dragFloat("UV Tile Length", &rope->uvTileLength, 0.05f, 0.0f, 100.0f, "%.2f m");
			trackEdit();
			EditorWidgets::checkbox("Casts Shadow##rope", &rope->castsShadow); trackEdit();
			EditorWidgets::assetDropSlot(ctx, "Material##rope", rope->materialAssetId,
			                             HE::AssetType::Material, "ropemat",
			                             "(none — drop a material here)", "material", true);

			// ── Attachments ─────────────────────────────────────────────────
			// Same picker the Camera Rig's target uses, and for the same reason:
			// a component refers to another entity by its EntityIdComponent UUID,
			// which is the only handle that survives a save.
			{
				std::vector<const char*> names{ "(none)" };
				std::vector<HE::UUID>    ids{ HE::UUID{} };
				for (auto [e, name] : registry.view<NameComponent>().each())
				{
					if (e == entity || e == world.rootEntity()) continue;
					if (!registry.all_of<TransformComponent>(e))  continue;
					const HE::UUID id = world.entityId(e);
					if (id == HE::UUID{}) continue;
					names.push_back(name.name.c_str());
					ids.push_back(id);
				}
				auto picker = [&](const char* label, HE::UUID& slot)
				{
					int current = 0;
					for (size_t i = 1; i < ids.size(); ++i)
						if (ids[i] == slot) { current = static_cast<int>(i); break; }
					if (Row::combo(label, &current, names.data(), static_cast<int>(names.size())))
					{
						// A picker commits on the click that closes the popup, and
						// that click leaves no deactivated item behind — trackEdit
						// would never see it, so the snapshot is taken by hand.
						if (undo) undo->snapshotNow();
						slot = ids[static_cast<size_t>(current)];
					}
				};
				picker("Attach Start", rope->attachStart);
				picker("Attach End",   rope->attachEnd);
			}

			// ── Control points ──────────────────────────────────────────────
			// One fixed label for every row, so the tooltip lookup and the help
			// audit both see a single control rather than "Point 0", "Point 1"
			// and so on, none of which could ever have an entry.
			ImGui::Spacing();
			EditorWidgets::subHeading("Control Points");
			hint("In the entity's own space. Fewer than two build nothing at all — "
			     "the viewport still shows the handles so an empty rope can be found.");
			for (int i = 0; i < static_cast<int>(rope->controlPoints.size()); ++i)
			{
				ImGui::PushID(i);
				Row::dragFloat3("Point", &rope->controlPoints[static_cast<size_t>(i)].x,
				                0.05f, -10000.0f, 10000.0f);
				trackEdit();
				// Removing one is a structural edit on a click, which is exactly
				// what trackEdit cannot see — snapshot before the erase.
				if (rope->controlPoints.size() > 2 &&
				    EditorWidgets::dangerSmallButton("Remove##ropept"))
				{
					if (undo) undo->snapshotNow();
					rope->controlPoints.erase(rope->controlPoints.begin() + i);
					--i;
				}
				ImGui::PopID();
			}
			if (ImGui::Button("+ Point"))
			{
				if (undo) undo->snapshotNow();
				// The new point continues the line the last two describe, so it
				// lands somewhere visible instead of on top of its predecessor,
				// where it would neither be draggable nor change the curve.
				const size_t n = rope->controlPoints.size();
				const glm::vec3 tail = n ? rope->controlPoints[n - 1] : glm::vec3(0.0f);
				const glm::vec3 step = (n >= 2) ? (tail - rope->controlPoints[n - 2])
				                               : glm::vec3(0.0f, -1.0f, 0.0f);
				rope->controlPoints.push_back(tail + step);
			}
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<RopeComponent>(entity); }
	}

	// ── Spline ──────────────────────────────────────────────────────────────
	// A line or an outline through its control points, in the entity's own space.
	// It renders nothing and builds nothing by itself: the viewport draws it as a
	// guide, and whatever uses it (a lake shore, a path) reads the points. The
	// Spline mode of the Scene toolbar draws and edits the same data; this is the
	// numeric view of it, and the way to type a point in exactly.
	if (auto* spline = registry.try_get<SplineComponent>(entity))
	{
		if (componentHeader("Spline", true, removed))
		{
			EditorWidgets::checkbox("Closed##spline", &spline->closed); trackEdit();

			char summary[96];
			std::snprintf(summary, sizeof summary, "%zu point%s, %.2f m long",
			              spline->controlPoints.size(),
			              spline->controlPoints.size() == 1 ? "" : "s",
			              HE::spline::Curve(*spline).length());
			ImGui::TextDisabled("%s", summary);
			if (spline->closed && spline->controlPoints.size() < 3)
				hint("A closed spline needs at least three points; with fewer it is drawn open.");

			// Each row is numbered ("Point 1" …), but asks for its help by the one
			// fixed key, so the help audit still sees a single control.
			ImGui::Spacing();
			EditorWidgets::subHeading("Control Points");
			const ImGuiStyle& st = ImGui::GetStyle();
			const float removeW = ImGui::CalcTextSize("Remove").x + st.FramePadding.x * 2.0f;
			for (int i = 0; i < static_cast<int>(spline->controlPoints.size()); ++i)
			{
				ImGui::PushID(i);
				char pointName[32];
				std::snprintf(pointName, sizeof pointName, "Point %d", i + 1);
				if (!Row::labelCell(pointName)) ImGui::TextUnformatted(pointName);
				// Room left for Remove on the same line.
				ImGui::SetNextItemWidth(-(removeW + st.ItemSpacing.x));
				Row::axisDrag("##pt", &spline->controlPoints[static_cast<size_t>(i)].x, 3,
				              0.05f, -100000.0f, 100000.0f);
				trackEdit();
				EditorWidgets::helpForKey("Spline/Point");
				// A spline may be emptied: every state on the way to a finished
				// line is a valid component, the viewport tool deletes down to
				// zero too.
				ImGui::SameLine();
				if (EditorWidgets::removeButton("Remove##splinept"))
				{
					if (undo) undo->snapshotNow();
					spline->controlPoints.erase(spline->controlPoints.begin() + i);
					--i;
				}
				ImGui::PopID();
			}
			if (EditorWidgets::button("Add Point"))
			{
				if (undo) undo->snapshotNow();
				// Carries on in the direction of the last segment, so the new point
				// is somewhere you can see and grab; a lone point steps along +X.
				const size_t n = spline->controlPoints.size();
				const glm::vec3 tail = n ? spline->controlPoints[n - 1] : glm::vec3(0.0f);
				glm::vec3 step = (n >= 2) ? (tail - spline->controlPoints[n - 2]) : glm::vec3(1.0f, 0.0f, 0.0f);
				if (glm::dot(step, step) < 1e-8f) step = glm::vec3(1.0f, 0.0f, 0.0f);
				spline->controlPoints.push_back(tail + step);
			}
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<SplineComponent>(entity); }
	}

	// ── Trail ───────────────────────────────────────────────────────────────
	// The other half of the same feature and the opposite data rate: nothing here
	// is geometry, it is the rule by which the entity drops points behind itself.
	// The band is triangulated from them every frame at extraction time.
	if (auto* trail = registry.try_get<TrailComponent>(entity))
	{
		if (componentHeader("Trail", true, removed))
		{
			EditorWidgets::checkbox("Visible##trail",  &trail->visible);  trackEdit();
			EditorWidgets::checkbox("Emitting", &trail->emitting); trackEdit();
			Row::dragFloat("Lifetime", &trail->lifetime, 0.01f, 0.0f, 60.0f, "%.2f s");
			trackEdit();
			Row::dragFloat("Min Vertex Distance", &trail->minVertexDistance,
			               0.005f, 0.0f, 10.0f, "%.3f m");
			trackEdit();
			Row::dragInt("Max Points", &trail->maxPoints, 1.0f, 2, 1024); trackEdit();
			Row::dragFloat("Start Width", &trail->startWidth, 0.01f, 0.0f, 50.0f, "%.2f m");
			trackEdit();
			Row::dragFloat("End Width",   &trail->endWidth,   0.01f, 0.0f, 50.0f, "%.2f m");
			trackEdit();

			static const char* kTrailAlign[] = { "Camera", "Frame" };
			int align = static_cast<int>(trail->alignment);
			if (Row::combo("Alignment", &align, kTrailAlign, 2))
			{
				if (undo) undo->snapshotNow();
				trail->alignment = static_cast<TrailAlignment>(align);
			}

			EditorWidgets::assetDropSlot(ctx, "Material##trail", trail->materialAssetId,
			                             HE::AssetType::Material, "trailmat",
			                             "(none — drop a material here)", "material", true);
			{
				EditorWidgets::WrapText wrap;
				hint("The band carries its age in uv.v — 0 at the tip, 1 at the tail. "
				     "Colour, opacity and fade come from the material graph reading "
				     "that, not from fields here.");
			}

			// Read-only, and the one thing in this section that is not a setting:
			// a trail with no points is invisible, and this is what tells the
			// difference between "not emitting" and "the entity has not moved".
			Row::labelText("Points", "%zu / %d", trail->points.size(), trail->maxPoints);
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<TrailComponent>(entity); }
	}

	// ── Water Obstacle ──────────────────────────────────────────────────────
	// Settings only: the foam is drawn from them every frame (HE::water::obstacleFoam), wherever the entity's mesh
	// bounds reach through running landscape water.
	if (auto* wo = registry.try_get<WaterObstacleComponent>(entity))
	{
		if (componentHeader("Water Obstacle", true, removed))
		{
			EditorWidgets::checkbox("Enabled##waterobstacle", &wo->enabled); trackEdit();
			Row::dragFloat("Foam",   &wo->foam,   0.01f, 0.0f, 4.0f,  "%.2f");   trackEdit();
			Row::dragFloat("Margin", &wo->margin, 0.01f, 0.0f, 10.0f, "%.2f m"); trackEdit();
			Row::dragFloat("Wake",   &wo->wake,   0.05f, 0.0f, 50.0f, "%.2f m"); trackEdit();
			EditorWidgets::assetDropSlot(ctx, "Foam Material##waterobstacle", wo->foamMaterial,
			                             HE::AssetType::Material, "obstaclefoam",
			                             "(none — no foam drawn)", "material", true);
			{
				EditorWidgets::WrapText wrap;
				hint("Foam shows where the water runs past the mesh bounds, and only while they reach "
				     "through the surface. Still water shows none.");
			}
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<WaterObstacleComponent>(entity); }
	}

	// The Rigid Body and Character Controller rows share one set of layer names;
	// built at the first use, since most entities carry neither component.
	std::optional<CollisionLayerNames> layerNames;
	const auto collisionLayers = [&]() -> const CollisionLayerNames&
	{
		if (!layerNames) layerNames.emplace(ctx);
		return *layerNames;
	};

	// ── Rigid Body ──────────────────────────────────────────────────────────
	if (auto* r = registry.try_get<RigidBodyComponent>(entity))
	{
		if (componentHeader("Rigid Body", true, removed))
		{
			static const char* kBodyTypes[] = { "Static", "Dynamic", "Kinematic" };
			int type = static_cast<int>(r->type);
			if (Row::combo("Body Type", &type, kBodyTypes, 3))
			{
				if (undo) undo->snapshotNow();
				r->type = static_cast<RigidBodyType>(type);
			}
			Row::dragFloat("Mass",        &r->mass,        0.1f, 0.0f, 100000.0f); trackEdit();
			Row::dragFloat("Friction",    &r->friction,    0.01f, 0.0f, 1.0f); trackEdit();
			Row::dragFloat("Restitution", &r->restitution, 0.01f, 0.0f, 1.0f); trackEdit();
			EditorWidgets::checkbox("2D Physics",   &r->is2D); trackEdit();
			// What water does to this body (Thema 179). Both are read at every physics
			// step, so changing them while the game plays takes effect at once, and
			// neither is part of what the body is built from: nothing is rebuilt.
			EditorWidgets::checkbox("Affected By Water", &r->affectedByWater); trackEdit();
			// "##rb": a CollapsingHeader opens no id scope, and the Environment's cloud
			// "Density" is a bare one too; the help lookup ignores the suffix.
			Row::dragFloat("Density##rb", &r->density, 10.0f, 0.0f, 20000.0f,
			               r->density > 0.0f ? "%.0f kg/m3" : "from mass"); trackEdit();
			r->density = std::max(0.0f, r->density);
			// Which channel this body sits in — what the project's collision
			// matrix looks up when it decides whether a pair may touch.
			collisionLayerRow("Collision Layer##rigidbody", &r->collisionLayer,
			                  collisionLayers(), undo);
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<RigidBodyComponent>(entity); }
	}

	// ── Collider ──────────────────────────────────────────────────────────────
	if (auto* col = registry.try_get<ColliderComponent>(entity))
	{
		if (componentHeader("Collider", true, removed))
		{
			// The entries line up 1:1 with ColliderShape's values, so the index is
			// the enumerator and a plain cast carries it both ways. A filtered
			// list would need a lookup table here and would drift from the enum
			// the first time a shape was added. What the cast does NOT survive is
			// a value that is not an enumerator at all — see the clamp below.
			static const char* kShapes[] = {
				"Box", "Sphere", "Capsule", "Mesh", "Convex Hull", "Height Field",
			};
			constexpr int kShapeCount = static_cast<int>(sizeof(kShapes) / sizeof(kShapes[0]));
			// A scene written by a different build — or a corrupted one — can
			// carry a value this enum does not have. Unclamped it went straight
			// into ImGui::Combo, which then asks its list clipper for a row past
			// the end of kShapes, and the switch below matched no case at all:
			// a Collider showing a blank Shape with no rows under it and no way
			// back except deleting the component.
			//
			// Clamped for the WIDGET only. col->shape is deliberately left as it
			// is: silently rewriting a component from a draw call is a scene edit
			// nobody asked for, that no undo entry covers and that would not even
			// mark the scene dirty — the file and what is on screen would quietly
			// disagree. Box is what PhysicsWorld falls back to for an unknown
			// shape anyway, so showing Box tells the truth about what collides.
			//
			// The combo reports a change only when a DIFFERENT index is picked,
			// and the widget already reads Box, so choosing Box is the one pick
			// that does not write the value back. The hint says so rather than
			// promising a repair that would not happen.
			const int  rawShape     = static_cast<int>(col->shape);
			const bool unknownShape = rawShape < 0 || rawShape >= kShapeCount;
			int        shape        = unknownShape ? 0 : rawShape;
			if (Row::combo("Shape", &shape, kShapes, kShapeCount))
			{
				if (undo) undo->snapshotNow();
				col->shape = static_cast<ColliderShape>(shape);
			}
			if (unknownShape && static_cast<int>(col->shape) == rawShape)
				hint("This collider's shape (%d) is not one this build knows, so physics "
				     "collides it as a Box and the rows below edit that Box. Pick any "
				     "other shape above to store a real value in the scene.",
				     rawShape);
			// Re-read: the combo may have just repaired it, and the size rows must
			// follow the value the author now sees rather than the one they had.
			const int           curShape   = static_cast<int>(col->shape);
			const ColliderShape shownShape = (curShape < 0 || curShape >= kShapeCount)
			                                     ? ColliderShape::Box
			                                     : col->shape;
			// The last three shapes take their geometry from the entity, so they
			// have no size rows at all — and each has a condition that decides
			// whether it will produce a body. Saying it here beats a log line the
			// author only finds after wondering why they fell through the world.
			const auto* rbForShape = registry.try_get<RigidBodyComponent>(entity);
			const bool  bodyIsStatic = !rbForShape || rbForShape->type == RigidBodyType::Static;
			switch (shownShape)
			{
			case ColliderShape::Box:
				Row::dragFloat3("Half Extents", &col->halfExtents.x, 0.01f, 0.001f, 100.0f); trackEdit();
				break;
			case ColliderShape::Sphere:
				Row::dragFloat("Radius", &col->radius, 0.01f, 0.001f, 100.0f); trackEdit();
				break;
			case ColliderShape::Capsule:
				Row::dragFloat("Radius",       &col->radius, 0.01f, 0.001f, 100.0f); trackEdit();
				Row::dragFloat("Total Height", &col->height, 0.01f, 0.001f, 100.0f); trackEdit();
				break;
			case ColliderShape::Mesh:
				hint("Collides as the entity's own mesh, triangle for triangle. "
				     "Level geometry, terrain props, anything that must not be a crate.");
				if (!registry.all_of<MeshComponent>(entity))
					hint("This entity has no Mesh, so there is no geometry to collide with.");
				if (!bodyIsStatic)
					hint("A triangle mesh can only be a static body. Set Body Type to"
					     "Static, or pick Convex Hull for something that moves.");
				break;
			case ColliderShape::ConvexHull:
				hint("Collides as the convex hull of the entity's own mesh — the shape "
				     "shrink-wrap gives you. Hollows and concave corners are filled in. "
				     "This is the shape to use for a dynamic body.");
				if (!registry.all_of<MeshComponent>(entity))
					hint("This entity has no Mesh, so there is no geometry to hull.");
				break;
			case ColliderShape::HeightField:
				hint("Collides as the entity's Landscape height field — one shape for the "
				     "whole terrain, independent of chunking and LOD.");
				if (!registry.all_of<TerrainComponent>(entity))
					hint("This entity has no Landscape, so there is no height field to use.");
				if (!bodyIsStatic)
					hint("A height field can only be a static body. Set Body Type to Static.");
				break;
			}
			EditorWidgets::checkbox("Is Trigger", &col->isTrigger); trackEdit();
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<ColliderComponent>(entity); }
	}

	// ── Joint ─────────────────────────────────────────────────────────────────
	// The rows follow the per-type table on JointComponent: a Fixed weld shows
	// no anchors at all, a hinge shows its axis and its limits, and only the two
	// types with one degree of freedom show a motor. Everything else would be a
	// field the author can set and physics never reads — the same trap the
	// Collider's shape switch avoids.
	if (auto* joint = registry.try_get<JointComponent>(entity))
	{
		if (componentHeader("Joint", true, removed))
		{
			// 1:1 with HE::JointType, like the Collider's shape list, so the
			// index IS the enumerator. Clamped for the widget only, and for the
			// same reason: a scene from a newer build must not leave the combo
			// showing nothing with no way back.
			static const char* kJointTypes[] = { "Fixed", "Point", "Hinge", "Slider", "Distance" };
			constexpr int kJointTypeCount = static_cast<int>(sizeof(kJointTypes) / sizeof(kJointTypes[0]));
			const int  rawType     = static_cast<int>(joint->type);
			const bool unknownType = rawType < 0 || rawType >= kJointTypeCount;
			int        typeIndex   = unknownType ? 0 : rawType;
			if (Row::combo("Type##joint", &typeIndex, kJointTypes, kJointTypeCount))
			{
				if (undo) undo->snapshotNow();
				joint->type = static_cast<JointType>(typeIndex);
			}
			if (unknownType && static_cast<int>(joint->type) == rawType)
				hint("This joint's type (%d) is not one this build knows, so physics builds "
				     "it as a Fixed weld. Pick any other type above to store a real value.",
				     rawType);
			const JointType shownType = (static_cast<int>(joint->type) < 0 ||
			                             static_cast<int>(joint->type) >= kJointTypeCount)
			                                ? JointType::Fixed : joint->type;

			// The other end, by UUID — the same picker the Rope's attachments
			// and the Camera Rig's target use, because a raw handle survives
			// neither a save nor a prefab.
			//
			// NOT filtered to entities that have a rigid body: an author places
			// the joint and the body in either order, and a picker that hid the
			// entity they are about to give a body to would read as a bug. The
			// hints below say what is missing instead.
			{
				std::vector<const char*> names{ "(none)" };
				std::vector<HE::UUID>    ids{ HE::UUID{} };
				for (auto [e, name] : registry.view<NameComponent>().each())
				{
					if (e == entity || e == world.rootEntity()) continue;
					if (!registry.all_of<TransformComponent>(e))  continue;
					const HE::UUID id = world.entityId(e);
					if (id == HE::UUID{}) continue;
					names.push_back(name.name.c_str());
					ids.push_back(id);
				}
				int current = 0;
				for (size_t i = 1; i < ids.size(); ++i)
					if (ids[i] == joint->target) { current = static_cast<int>(i); break; }
				if (Row::combo("Target##joint", &current, names.data(),
				               static_cast<int>(names.size())))
				{
					// A picker commits on the click that closes the popup, which
					// leaves no deactivated item behind for trackEdit to see.
					if (undo) undo->snapshotNow();
					joint->target = ids[static_cast<size_t>(current)];
				}
			}

			// What physics will refuse, said here rather than left to a log line
			// the author finds after wondering why the door does not swing.
			const auto* ownBody = registry.try_get<RigidBodyComponent>(entity);
			if (!ownBody)
				hint("This entity has no Rigid Body, so there is nothing to joint. A "
				     "Character Controller is not one.");
			if (joint->target == HE::UUID{})
				hint("No other entity picked yet, so no joint is built.");
			else
			{
				const Entity other = world.findByEntityId(joint->target);
				const auto*  otherBody = (other != entt::null && registry.valid(other))
				                             ? registry.try_get<RigidBodyComponent>(other)
				                             : nullptr;
				if (other == entt::null)
					hint("The entity this points at is not in the scene, so no joint is built.");
				else if (!otherBody)
					hint("The entity this points at has no Rigid Body, so no joint is built.");
				else if (ownBody && ownBody->type == RigidBodyType::Static &&
				         otherBody->type == RigidBodyType::Static)
					hint("Both bodies are Static, so nothing could ever move and the joint "
					     "is refused. Make one of them Dynamic or Kinematic.");
			}

			switch (shownType)
			{
			case JointType::Fixed:
				hint("Welds the two bodies in the pose they are already in — no anchors to "
				     "author. For an object broken into pieces that should hold together "
				     "until something hits it hard enough.");
				break;
			case JointType::Point:
				Row::dragFloat3("Anchor A", &joint->anchorA.x, 0.01f, -10000.0f, 10000.0f);
				trackEdit();
				hint("One shared ball socket, in this entity's own space. Both bodies hang "
				     "from that point and turn freely about it — the link of a chain.");
				break;
			case JointType::Hinge:
				Row::dragFloat3("Anchor A", &joint->anchorA.x, 0.01f, -10000.0f, 10000.0f);
				trackEdit();
				Row::dragFloat3("Axis", &joint->axis.x, 0.01f, -1.0f, 1.0f);
				trackEdit();
				Row::dragFloat("Min Limit", &joint->minLimit, 1.0f, -180.0f, 180.0f, "%.1f°");
				trackEdit();
				Row::dragFloat("Max Limit", &joint->maxLimit, 1.0f, -180.0f, 180.0f, "%.1f°");
				trackEdit();
				break;
			case JointType::Slider:
				Row::dragFloat3("Axis", &joint->axis.x, 0.01f, -1.0f, 1.0f);
				trackEdit();
				Row::dragFloat("Min Limit", &joint->minLimit, 0.01f, -1000.0f, 1000.0f, "%.2f m");
				trackEdit();
				Row::dragFloat("Max Limit", &joint->maxLimit, 0.01f, -1000.0f, 1000.0f, "%.2f m");
				trackEdit();
				hint("Travel is measured from the pose the two bodies are authored in, so a "
				     "drawer starts closed at 0.");
				break;
			case JointType::Distance:
				Row::dragFloat3("Anchor A", &joint->anchorA.x, 0.01f, -10000.0f, 10000.0f);
				trackEdit();
				Row::dragFloat3("Anchor B", &joint->anchorB.x, 0.01f, -10000.0f, 10000.0f);
				trackEdit();
				Row::dragFloat("Min Limit", &joint->minLimit, 0.01f, 0.0f, 1000.0f, "%.2f m");
				trackEdit();
				Row::dragFloat("Max Limit", &joint->maxLimit, 0.01f, 0.0f, 1000.0f, "%.2f m");
				trackEdit();
				hint("The one type that reads both anchors — a rope runs from a point on "
				     "this entity to a point on the other one.");
				break;
			}
			if ((shownType == JointType::Hinge || shownType == JointType::Slider ||
			     shownType == JointType::Distance) && joint->minLimit >= joint->maxLimit)
				hint("Min at or above Max means no limit: the hinge turns all the way round, "
				     "the slider has no stops, the rope keeps whatever length it was placed "
				     "at.");

			// Motor: the two types with a single axis to drive along, and nobody
			// else. Showing the rows on a Point joint would be offering a setting
			// physics refuses.
			if (shownType == JointType::Hinge || shownType == JointType::Slider)
			{
				ImGui::Spacing();
				EditorWidgets::subHeading("Motor");
				Row::dragFloat("Motor Target Speed", &joint->motorTarget, 0.05f,
				               -100.0f, 100.0f,
				               shownType == JointType::Hinge ? "%.2f rad/s" : "%.2f m/s");
				trackEdit();
				Row::dragFloat("Motor Max Force", &joint->motorMaxForce, 1.0f, 0.0f, 1000000.0f,
				               shownType == JointType::Hinge ? "%.0f N·m" : "%.0f N");
				trackEdit();
				hint("Max Force is the switch: at 0 the motor is off. A target speed of 0 "
				     "with force behind it is a brake that holds the joint where it is.");
			}

			ImGui::Spacing();
			Row::dragFloat("Break Force", &joint->breakForce, 10.0f, 0.0f, 10000000.0f, "%.0f N");
			trackEdit();
			EditorWidgets::checkbox("Collide Connected", &joint->collideConnected);
			trackEdit();
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<JointComponent>(entity); }
	}

	// ── Character Controller ──────────────────────────────────────────────────
	if (auto* cc = registry.try_get<CharacterControllerComponent>(entity))
	{
		if (componentHeader("Character Controller", true, removed))
		{
			Row::dragFloat("Slope Limit (deg)", &cc->slopeLimit, 0.5f, 1.0f, 90.0f); trackEdit();
			Row::dragFloat("Step Height (m)",   &cc->stepHeight, 0.01f, 0.0f, 2.0f); trackEdit();
			Row::dragFloat("Skin Width (m)",    &cc->skinWidth,  0.001f, 0.001f, 0.5f); trackEdit();
			Row::dragFloat("Mass (kg)",          &cc->mass,       0.5f, 1.0f, 500.0f); trackEdit();
			Row::dragFloat("Gravity (m/s²)",     &cc->gravity,    0.1f, 0.0f, 30.0f); trackEdit();
			// Jump height is not authored directly: it falls out of this against
			// Gravity above, so the two rows sit next to each other.
			Row::dragFloat("Jump Speed (m/s)",   &cc->jumpSpeed,  0.1f, 0.0f, 30.0f); trackEdit();
			// The character's OWN channel, separate from the RigidBodyComponent's
			// because a character need not have one. It decides what BLOCKS the
			// character as it walks.
			collisionLayerRow("Collision Layer##character", &cc->collisionLayer,
			                  collisionLayers(), undo);
			ImGui::Separator();
			ImGui::BeginDisabled(true);
			EditorWidgets::checkbox("Is Grounded", &cc->isGrounded);
			// The other half of "why did that jump not fire": the jump is still
			// granted for a moment after the feet leave the ground, and this is
			// the number that decides it.
			float airTime = cc->airTime;
			Row::dragFloat("Air Time (s)", &airTime, 0.0f);
			float v[3] = { cc->velocity.x, cc->velocity.y, cc->velocity.z };
			Row::dragFloat3("Velocity", v, 0.0f);
			ImGui::EndDisabled();
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<CharacterControllerComponent>(entity); }
	}

	// ── Save State (savegames) ──────────────────────────────────────────────
	if (auto* ss = registry.try_get<SaveStateComponent>(entity))
	{
		if (componentHeader("Save State", true, removed))
		{
			EditorWidgets::checkbox("Enabled", &ss->enabled); trackEdit();
			hint("Lets scripts write this entity's state into the active save "
			     "(entity.saveState) and re-apply it later (entity.applySavedState). "
			     "Play mode only; the attributes below choose what is captured.");
			ImGui::BeginDisabled(!ss->enabled);
			// Scoped ids: these read "Transform"/"Visibility", and so do the
			// COMPONENT HEADERS further up. ImGui derives an id from the label,
			// so two of them in one window are the same widget as far as it is
			// concerned — which is what the "conflicting ID" warning reports.
			EditorWidgets::checkbox("Transform##savestate", &ss->saveTransform); trackEdit();
			EditorWidgets::checkbox("Visibility##savestate", &ss->saveVisibility); trackEdit();
			EditorWidgets::checkbox("Script Variables", &ss->saveScriptVars); trackEdit();
			ImGui::EndDisabled();
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<SaveStateComponent>(entity); }
	}

	// ── Streaming (where it lives in a scene split into cells) ──────────────
	if (auto* st = registry.try_get<StreamingComponent>(entity))
	{
		if (componentHeader("Streaming", true, removed))
		{
			int mode = static_cast<int>(st->mode);
			if (Row::comboZ("Mode##streaming", &mode, "Auto Resident "))
				st->mode = mode == 0 ? StreamingComponent::Mode::Auto : StreamingComponent::Mode::Resident;
			trackEdit();
			hint("Read when the scene is split into cells (Streaming tab). Resident keeps this "
			     "entity, and the top-level subtree it is in, in the always-loaded base scene; "
			     "Auto leaves it to the splitter. Split again after changing it.");
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<StreamingComponent>(entity); }
	}

	// ── Script (Lua / Python / HorizonCode class) ───────────────────────────
	if (auto* s = registry.try_get<ScriptComponent>(entity))
	{
		if (componentHeader("Script", true, removed))
		{
			// This one slot carries every language. A .lua/.py asset runs on
			// ScriptContext; a HorizonCode CLASS asset runs on EntityHost, which
			// is what gives that entity the Entity lifecycle and the physics
			// contacts. The split is the asset's type, so there is deliberately
			// no second "code on this entity" component to keep in sync.
			{
				const HE::UUID before = s->scriptAssetId;
				// The preview resolves through getHorizonCodeClass rather than a
				// scan: it answers null for an id that is not a loaded class, so
				// an entity scripted in Lua reads "(script)" instead of costing
				// a content-tree walk every frame.
				const HorizonCodeClassAsset* cur =
					(ctx.contentManager && s->scriptAssetId != HE::UUID{})
						? ctx.contentManager->getHorizonCodeClass(s->scriptAssetId) : nullptr;
				// From the PATH, not from `name`. `name` is whatever the META
				// chunk was written with at creation ("NewClass"), and renaming
				// the file never rewrites it — so it would show the default
				// forever, while the list below (and the content browser, and
				// the class tab) all call the asset by its file stem.
				const std::string curLabel =
					cur ? HcEditorUtil::castTargetLabel(cur->path) : std::string();
				const char* preview = !curLabel.empty() ? curLabel.c_str()
				                    : (s->scriptAssetId == HE::UUID{} ? "(none)" : "(script)");
				const bool classOpen = ImGui::BeginCombo("Class", preview);
				if (!classOpen) EditorWidgets::helpForLabel("Class");
				if (classOpen)
				{
					// The scan happens only while the list is open — the same
					// rule the Create Object picker follows.
					if (ImGui::Selectable("(none)", s->scriptAssetId == HE::UUID{}))
						s->scriptAssetId = HE::UUID{};
					for (const auto& c : HcEditorUtil::listHorizonCodeClasses(ctx.contentManager))
					{
						const HE::UUID id = ctx.contentManager
							? ctx.contentManager->loadAsset(c.path) : HE::UUID{};
						if (ImGui::Selectable((c.label + "##" + c.path).c_str(),
						                      id == s->scriptAssetId))
							s->scriptAssetId = id;
					}
					ImGui::EndCombo();
				}
				if (s->scriptAssetId != before) trackEdit();
			}
			hint("A HorizonCode class asset. Its base class decides what runs: an "
			     "Entity class gets BeginPlay/Tick and the physics contacts.");

			char buf[256];
			std::strncpy(buf, s->moduleName.c_str(), sizeof(buf) - 1);
			buf[sizeof(buf) - 1] = '\0';
			if (Row::inputText("Script Name", buf, sizeof(buf)))
			{
				s->moduleName = buf;
				trackEdit();
			}
			hint("Logical name matching ScriptEngine::loadScript(name, source). The script "
			     "must export onBeginPlay(self) and/or onTick(self, dt). Ignored for a "
			     "HorizonCode class.");
			EditorWidgets::checkbox("Enabled", &s->enabled); trackEdit();

			// ── Declared properties (M.properties table) ──────────────────
			if (ctx.propScriptEngine && ctx.contentManager && !s->moduleName.empty())
			{
				const ScriptAsset* asset = nullptr;
				if (s->scriptAssetId != HE::UUID{})
					asset = ctx.contentManager->getScript(s->scriptAssetId);
				if (asset && !asset->sourceCode.empty())
				{
					if (!ctx.propScriptEngine->isScriptLoaded(s->moduleName))
						ctx.propScriptEngine->loadScript(s->moduleName, asset->sourceCode);
					auto defs = ctx.propScriptEngine->getScriptProperties(s->moduleName);
					if (!defs.empty())
					{
						EditorWidgets::subHeading("Script Properties");
						for (const auto& def : defs)
						{
							auto it = s->properties.find(def.name);
							if (it == s->properties.end())
							{
								s->properties[def.name] = def.defaultVal;
								it = s->properties.find(def.name);
							}
							ScriptPropValue& val = it->second;
							switch (val.type)
							{
							case ScriptPropType::Float:
								if (Row::dragFloat(def.name.c_str(), &val.f, 0.1f)) trackEdit();
								break;
							case ScriptPropType::Int:
								if (Row::dragInt(def.name.c_str(), &val.i)) trackEdit();
								break;
							case ScriptPropType::Bool:
								if (EditorWidgets::checkbox(def.name.c_str(), &val.b)) trackEdit();
								break;
							case ScriptPropType::String:
							{
								char sbuf[256];
								std::strncpy(sbuf, val.s.c_str(), sizeof(sbuf) - 1);
								sbuf[sizeof(sbuf) - 1] = '\0';
								if (Row::inputText(def.name.c_str(), sbuf, sizeof(sbuf)))
								{
									val.s = sbuf;
									trackEdit();
								}
								break;
							}
							}
						}
					}
				}
			}
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<ScriptComponent>(entity); }
	}

	// ── Terrain ─────────────────────────────────────────────────────────────
	if (auto* t = registry.try_get<TerrainComponent>(entity))
	{
		if (componentHeader("Terrain", true, removed))
		{
			bool changed = false;
			changed |= Row::dragFloat("Width (X)##tc",    &t->sizeX,      1.0f,  1.0f, 10000.0f, "%.1f m"); trackEdit();
			changed |= Row::dragFloat("Depth (Z)##tc",    &t->sizeZ,      1.0f,  1.0f, 10000.0f, "%.1f m"); trackEdit();
			int res = static_cast<int>(t->resolution);
			if (Row::sliderInt("Resolution##tc", &res, 2, 512)) { t->resolution = static_cast<uint32_t>(res); changed = true; }
			trackEdit();
			changed |= Row::dragFloat("Height Scale##tc", &t->heightScale, 0.5f,  0.0f, 1000.0f,  "%.1f m"); trackEdit();

			// The generated UVs run 0..uvTiling over the WHOLE landscape, so at 1
			// a texture is stretched across every metre of it. This is the knob
			// that makes a terrain texture tile instead of smear.
			changed |= Row::dragFloat("Texture Tiling##tc", &t->uvTiling, 0.25f, 0.01f, 4096.0f, "%.2f x"); trackEdit();
			hint("How often the material's texture repeats across the whole terrain. "
			     "For a texture that should cover N metres, use Width / N.");
			if (ImGui::SmallButton("Set for 4 m tiles##tcuv"))
				{ t->uvTiling = std::max(0.01f, t->sizeX / 4.0f); changed = true; trackEdit(); }
			// Authored LOD aggressiveness — now persisted with the scene.
			changed |= Row::dragFloat("LOD Distance##tc", &t->lodDistanceScale, 0.05f, 0.1f, 20.0f, "%.2f x"); trackEdit();
			hint("Higher = keep full detail farther from the camera.");

			// Tessellation: a level finer than LOD0 for the chunks near the
			// camera, smooth between the height samples, plus a detail map's
			// displacement. Any change rebuilds the chunks (changed → dirty).
			EditorWidgets::subHeading("Tessellation");
			{
				static const char* const kFactors[] = { "Off", "2x", "4x" };
				int f = t->tessellationFactor >= 4 ? 2 : (t->tessellationFactor >= 2 ? 1 : 0);
				if (Row::combo("Tessellation##tc", &f, kFactors, 3))
					{ t->tessellationFactor = f == 2 ? 4 : (f == 1 ? 2 : 1); changed = true; }
				trackEdit();
				ImGui::BeginDisabled(t->tessellationFactor <= 1);
				changed |= Row::dragFloat("Tess Distance##tc", &t->tessellationDistance,
				                          1.0f, 1.0f, 2000.0f, "%.0f m"); trackEdit();
				if (EditorWidgets::assetDropSlot(ctx, "Displacement", t->displacementTexture,
				        HE::AssetType::Texture, "tcdisp",
				        "(none — smooth only)", "texture",
				        /*showClear=*/true) != EditorWidgets::SlotAction::None)
					changed = true;
				EditorWidgets::helpForKey("Terrain/Displacement");
				changed |= Row::dragFloat("Disp. Strength##tc", &t->displacementStrength,
				                          0.01f, 0.0f, 10.0f, "%.2f m"); trackEdit();
				changed |= Row::dragFloat("Disp. Tiling##tc", &t->displacementTiling,
				                          0.25f, 0.0f, 4096.0f,
				                          t->displacementTiling > 0.0f ? "%.2f x" : "= texture tiling");
				trackEdit();
				ImGui::EndDisabled();
			}

			// Water: where the sheets of this landscape's lakes and brushed water
			// end against the ground. The water's own settings, so they go through
			// setShoreClip and stay out of `changed` — which would regenerate every
			// chunk of the landscape for a flag that only the water reads.
			EditorWidgets::subHeading("Water");
			{
				bool clip = t->water.clipToGround;
				if (EditorWidgets::checkbox("Clip To Ground##tcw", &clip))
					HE::water::setShoreClip(*t, clip, t->water.shoreOvershoot);
				trackEdit();
				ImGui::BeginDisabled(!t->water.clipToGround);
				float over = t->water.shoreOvershoot;
				if (Row::dragFloat("Shore Overshoot##tcw", &over, 0.01f, 0.0f,
				                   HE::water::kMaxShoreOvershoot, "%.2f m"))
					HE::water::setShoreClip(*t, t->water.clipToGround, over);
				trackEdit();
				ImGui::EndDisabled();
				// The material every sheet of this landscape draws with (its Flow/Stream/Tessellation
				// variants are made from it); the surface pass picks a change up on its next tick.
				const HE::UUID before = t->water.material;
				EditorWidgets::assetDropSlot(ctx, "Water Material##tcw", t->water.material,
				                             HE::AssetType::Material, "watermat",
				                             "(none — drop a material here)", "material", true);
				if (t->water.material != before) t->water.dirty = true;
				// The particle graphs a fall's spray is made of: the surface pass places and tunes them; a
				// changed one is taken up when the water next changes (or now, with the revision bumped).
				const HE::UUID fallBefore[3] = { t->water.fallCurtain, t->water.fallDrops, t->water.fallMist };
				EditorWidgets::assetDropSlot(ctx, "Fall Curtain##tcw", t->water.fallCurtain,
				                             HE::AssetType::ParticleSystem, "fallcurtain",
				                             "(none — no curtain)", "particle system", true);
				EditorWidgets::assetDropSlot(ctx, "Fall Drops##tcw", t->water.fallDrops,
				                             HE::AssetType::ParticleSystem, "falldrops",
				                             "(none — no drops)", "particle system", true);
				EditorWidgets::assetDropSlot(ctx, "Fall Mist##tcw", t->water.fallMist,
				                             HE::AssetType::ParticleSystem, "fallmist",
				                             "(none — no mist)", "particle system", true);
				if (t->water.fallCurtain != fallBefore[0] || t->water.fallDrops != fallBefore[1] ||
				    t->water.fallMist != fallBefore[2])
					++t->water.revision;
			}

			// Noise is a one-time creation input: it is baked into editable
			// heights when the landscape is created, so these are read-only here
			// (shown for reference) and can no longer change the terrain.
			EditorWidgets::subHeading("Noise (set at creation)");
			ImGui::BeginDisabled();
			Row::inputInt("Seed##tc",       &t->seed);
			int oct = t->octaves;
			Row::sliderInt("Octaves##tc", &oct, 1, 8);
			Row::dragFloat("Frequency##tc",  &t->frequency,  0.01f, 0.01f, 16.0f);
			Row::dragFloat("Lacunarity##tc", &t->lacunarity, 0.01f, 1.0f,  8.0f);
			Row::dragFloat("Gain##tc",       &t->gain,       0.01f, 0.0f,  1.0f);
			ImGui::EndDisabled();

			if (changed) t->dirty = true;

			// The other way to a height field: a greyscale picture. Shared with
			// the Landscape panel, so the two say and do the same thing.
			TerrainTools::drawHeightmapBlock(ctx, entity);
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<TerrainComponent>(entity); }
	}

	// ── Tile Landscape (the world-scale landscape, Thema 326) ───────────────
	if (registry.try_get<LandscapeWorldComponent>(entity))
	{
		if (componentHeader("Tile Landscape", true, removed))
			LandscapeWorldTools::drawSection(ctx, entity, trackEdit);
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<LandscapeWorldComponent>(entity); }
	}

	// ── Landscape Stamp (a heightmap laid over the tile landscape) ──────────
	// Nothing here has to ask for a rebuild: LandscapeStampSync compares what the stamps say with what it last handed over.
	if (auto* ls = registry.try_get<LandscapeStampComponent>(entity))
	{
		if (componentHeader("Landscape Stamp", true, removed))
		{
			EditorWidgets::checkbox("Enabled##lstamp", &ls->enabled); trackEdit();
			EditorWidgets::assetDropSlot(ctx, "Heightmap", ls->textureId, HE::AssetType::Texture,
			                             "lstamptex", "(none — drop a texture here)", "texture", true);
			// A file keeps 16 bits (65 536 height steps); the texture asset above has 8 (256). The file wins when both are set.
			Row::inputText("Heightmap File##lstamp", &ls->heightmapFile); trackEdit();
			if (EditorWidgets::button("Browse Heightmap...##lstamp")) LandscapeWorldTools::browseStampFile(ctx, entity);
			ImGui::SameLine();
			// The Stamp Heightmap tab, with this stamp's file in it (none: a new picture, assigned from there).
			if (EditorWidgets::button("Edit Heightmap...##lstamp")) HE::StampHeightmap::requestEdit(ls->heightmapFile);
			static const char* const kStampChannels[] = { "Red", "Green", "Blue", "Alpha", "Luminance" };
			ls->channel = std::clamp(ls->channel, 0, 4);
			Row::combo("Channel##lstamp", &ls->channel, kStampChannels, 5); trackEdit();
			Row::dragFloat("Size##lstamp", &ls->sizeM, 1.0f, 1.0f, 100000.0f, "%.0f m"); trackEdit();
			Row::dragFloat("Height##lstamp", &ls->heightM, 0.5f, -10000.0f, 10000.0f, "%.1f m"); trackEdit();
			Row::sliderFloat("Falloff##lstamp", &ls->falloff, 0.0f, 1.0f, "%.2f"); trackEdit();
			hint("Move, turn and scale the entity to place the stamp. The texture's red channel is added to the ground; "
			     "the landscape itself is not changed until an export bakes the stamps in.");
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<LandscapeStampComponent>(entity); }
	}

	// ── Audio Source ────────────────────────────────────────────────────────
	if (auto* a = registry.try_get<AudioSourceComponent>(entity))
	{
		if (componentHeader("Audio Source", true, removed))
		{
			EditorWidgets::WrapText wrap;   // the 128-bit asset id needs two lines here
			char buf[64];
			snprintf(buf, sizeof(buf), "%llu:%llu", (unsigned long long)a->assetId.hi,
			         (unsigned long long)a->assetId.lo);
			Row::labelText("Asset ID", "%s", buf);
			std::string bus = a->busName;
			if (busRow(ctx, "Bus##as", bus)) { if (undo) undo->snapshotNow(); a->busName = bus; }
			Row::dragFloat("Volume##as", &a->volume, 0.01f, 0.0f, 2.0f); trackEdit();
			Row::dragFloat("Pitch##as",  &a->pitch,  0.01f, 0.1f, 4.0f); trackEdit();
			EditorWidgets::checkbox("Loop##as",        &a->loop);        trackEdit();
			EditorWidgets::checkbox("Play on Start##as",&a->playOnStart); trackEdit();
			EditorWidgets::checkbox("Spatial##as",     &a->spatial);     trackEdit();
			if (a->spatial)
			{
				Row::dragFloat("Inner Range##as",   &a->innerRange,    0.1f, 0.0f, 1000.0f, "%.1f m"); trackEdit();
				Row::dragFloat("Range##as",         &a->range,         0.5f, 0.0f, 1000.0f, "%.1f m"); trackEdit();
				static const char* const kAttenuation[] = { "Linear", "Inverse", "Exponential", "None" };
				int model = static_cast<int>(a->attenuation);
				if (Row::combo("Attenuation##as", &model, kAttenuation, 4))
					a->attenuation = static_cast<AudioAttenuation>(model);
				trackEdit();
				if (a->attenuation != AudioAttenuation::None)
				{
					Row::dragFloat("Rolloff Factor##as", &a->rolloffFactor, 0.1f, 0.0f, 10.0f, "%.2f");
					trackEdit();
				}

				// The curve the numbers above describe, gain over distance from
				// the source out to the range. Drawn from the same function the
				// engine's model was transcribed into, so the picture is what
				// will be heard rather than an illustration of the idea.
				{
					float curve[64];
					const float far = std::max(a->range, a->innerRange + 0.01f);
					for (int i = 0; i < 64; ++i)
						curve[i] = attenuationGain(a->attenuation, far * float(i) / 63.0f,
						                           a->innerRange, a->range, a->rolloffFactor);
					char overlay[48];
					std::snprintf(overlay, sizeof(overlay), "0 m .. %.0f m", far);
					ImGui::TextUnformatted("Falloff");
					EditorWidgets::helpForKey("Audio Source/Falloff");
					ImGui::PlotLines("##asfalloff", curve, 64, 0, overlay, 0.0f, 1.0f,
					                 ImVec2(-FLT_MIN, 48.0f));
					EditorWidgets::helpForKey("Audio Source/Falloff");
				}

				// A source that is playing follows the edit: the engine holds
				// the falloff on the voice, and a change here would otherwise be
				// heard only on the next play.
				if (a->handle != 0 && ctx.audioEngine)
					ctx.audioEngine->setSoundAttenuation(a->handle, a->attenuation,
					                                     a->innerRange, a->range, a->rolloffFactor);
			}
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<AudioSourceComponent>(entity); }
	}

	// ── Audio Listener ──────────────────────────────────────────────────────
	if (auto* l = registry.try_get<AudioListenerComponent>(entity))
	{
		if (componentHeader("Audio Listener", true, removed))
		{
			Row::dragFloat("Master Volume##al", &l->masterVolume, 0.01f, 0.0f, 2.0f); trackEdit();
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<AudioListenerComponent>(entity); }
	}

	// ── Particle System ─────────────────────────────────────────────────────
	// The emitter config lives in a ParticleGraphAsset (authored in the Particle
	// Graph Editor tab, same "asset instead of inline fields" move Material made) —
	// this section is just the asset slot + per-instance runtime controls.
	if (auto* ps = registry.try_get<ParticleSystemComponent>(entity))
	{
		if (componentHeader("Particle System", true, removed))
		{
			EditorWidgets::WrapText wrap;
			// Both assigning and clearing re-resolve the emitter config.
			if (EditorWidgets::assetDropSlot(ctx, "Asset", ps->particleAssetId,
					HE::AssetType::ParticleSystem, "psslot",
					"(none — drop a particle system here)", "particle system",
					/*showClear=*/true) != EditorWidgets::SlotAction::None)
				ParticleSystem::markConfigDirty(*ps);

			EditorWidgets::checkbox("Playing##ps", &ps->playing); trackEdit();
			EditorWidgets::checkbox("Destroy When Finished##ps", &ps->destroyWhenFinished); trackEdit();
			ImGui::Text("Live: %zu", ps->particles.size());
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<ParticleSystemComponent>(entity); }
	}

	// ── Foliage ──────────────────────────────────────────────────────────────
	if (auto* folc = registry.try_get<FoliageComponent>(entity))
	{
		if (componentHeader("Foliage", true, removed))
		{
			EditorWidgets::WrapText wrap;
			// One row per layer (one kind of plant: grass, a bush, a tree), the
			// chosen one's fields below. The Landscape panel's Foliage brush paints
			// the same chosen layer (FoliageComponent::activeLayer), so picking a
			// layer here and painting it there go together.
			if (folc->layers.empty()) folc->layers.emplace_back();   // never empty, see FoliageComponent
			folc->activeLayer = static_cast<int>(folc->activeIndex());
			for (size_t i = 0; i < folc->layers.size(); ++i)
			{
				FoliageLayer& l = folc->layers[i];
				ImGui::PushID(static_cast<int>(i));
				EditorWidgets::checkbox("##folvis", &l.visible); trackEdit();
				EditorWidgets::helpForKey("Foliage/Layer Visible");
				ImGui::SameLine();
				const std::string label = foliageLayerLabel(l, i) + "  ("
				                        + std::to_string(l.cachedInstances.size()) + ")";
				if (ImGui::Selectable(label.c_str(), folc->activeLayer == static_cast<int>(i)))
					folc->activeLayer = static_cast<int>(i);
				EditorWidgets::helpForKey("Foliage/Layer");
				ImGui::PopID();
			}
			ImGui::BeginDisabled(folc->layers.size() >= FoliageComponent::kMaxLayers);
			if (EditorWidgets::smallButton("Add Layer##fol"))
			{
				if (undo) undo->snapshotNow("Add Foliage Layer");
				folc->addLayer();
			}
			ImGui::EndDisabled();
			EditorWidgets::helpForLabel("Add Layer##fol");
			ImGui::SameLine();
			// The last layer stays: a component without one would be a component
			// that does nothing, and removing the component says that better.
			ImGui::BeginDisabled(folc->layers.size() <= 1);
			if (EditorWidgets::dangerSmallButton("Remove Layer##fol"))
			{
				if (undo) undo->snapshotNow("Remove Foliage Layer");
				folc->layers.erase(folc->layers.begin() + static_cast<std::ptrdiff_t>(folc->activeIndex()));
				folc->activeLayer = static_cast<int>(folc->activeIndex());
			}
			ImGui::EndDisabled();
			EditorWidgets::helpForLabel("Remove Layer##fol");
			ImGui::Separator();

			FoliageLayer* fol = folc->active();
			Row::inputText("Name##fol", &fol->name); trackEdit();
			// The engine's own layer meshes (Engine/Meshes, written by mesh_gen) with the
			// settings that suit them: mesh, detail levels, density, shadows and the
			// placement rules. Everything stays editable below; applying overwrites it.
			{
				// The kinds are the texture group's (Thema 233): the group of the entity's landscape
				// material, Mountains (the six of Thema 180) when it has none. The combo index is a
				// place in that list, so it is clamped every frame, never kept across a group switch.
				const auto* groupMat = registry.try_get<MaterialComponent>(entity);
				const HE::AutoLandscapeGroupId group = groupMat ? HE::layerMeshGroupOfMaterial(groupMat->materialAssetId)
				                                                : HE::AutoLandscapeGroupId::Mountains;
				const HE::LayerMeshSet kindSet = HE::layerMeshKindsOfGroup(group);
				std::string kindItems;
				for (int i = 0; i < kindSet.count; ++i) { kindItems += HE::layerMeshKindName(kindSet.kinds[i]); kindItems.push_back('\0'); }
				static int presetKind = 0;
				presetKind = std::clamp(presetKind, 0, kindSet.count - 1);
				Row::comboZ("Mesh Preset##fol", &presetKind, kindItems.c_str());
				ImGui::SameLine();
				if (EditorWidgets::smallButton("Apply Preset##fol"))
				{
					if (undo) undo->snapshotNow("Apply Foliage Mesh Preset");
					const HE::LayerMeshKind kind = kindSet.kinds[presetKind];
					HE::applyLayerMeshPreset(*fol, kind, group);
					// The meshes are engine FILES: nothing loads them on its own, and a mesh
					// that is not resident draws as the fallback cube without a word (see the
					// cross card below). By UUID once the engine folder is scanned, else by path.
					for (int lv = 0; lv < HE::layerMeshLevelCount(kind) && ctx.contentManager; ++lv)
						if (!ctx.contentManager->ensureResident(HE::layerMeshLevelId(kind, lv))
						    && ctx.contentManager->loadAsset(HE::layerMeshLevelPath(kind, lv)) != HE::layerMeshLevelId(kind, lv))
							HE_LOG_WARN(Editor, "Foliage: the engine mesh %s is not available — the layer draws the fallback mesh",
							            HE::layerMeshLevelPath(kind, lv).c_str());
					trackEdit();
				}
				EditorWidgets::helpForLabel("Apply Preset##fol");
			}
			// The layer had no way to be pointed at a mesh from here at all:
			// a Foliage component added from "Add Component" kept a null mesh
			// and scattered nothing, with only a log line to say why. Same
			// drop-target shape as the Mesh component's slot above.
			if (EditorWidgets::assetDropSlot(ctx, "Mesh", fol->meshAssetId,
					HE::AssetType::StaticMesh, "folmeshslot",
					"(none — drop a mesh here; nothing is scattered)", "static mesh",
					/*showClear=*/true) != EditorWidgets::SlotAction::None)
				fol->dirty = true;
			EditorWidgets::helpForKey("Foliage/Mesh");
			if (EditorWidgets::assetDropSlot(ctx, "Material", fol->materialAssetId,
					HE::AssetType::Material, "folmatslot",
					"(none — the mesh's own)", "material",
					/*showClear=*/true) != EditorWidgets::SlotAction::None)
			{
				fol->dirty = true;
				if (ctx.renderer && fol->materialAssetId != HE::UUID{})
					ctx.renderer->InvalidateMaterial(fol->materialAssetId);
			}
			EditorWidgets::helpForKey("Foliage/Material");
			Row::dragFloat("Density##fol",       &fol->density,      0.01f, 0.001f, 10.f); if (ImGui::IsItemDeactivatedAfterEdit()) { fol->dirty = true; trackEdit(); }
			Row::dragFloat("Draw Distance##fol", &fol->drawDistance, 1.0f,  1.0f,  500.f); trackEdit();
			Row::dragFloat("Min Scale##fol",     &fol->minScale,     0.01f, 0.01f, 10.f);  if (ImGui::IsItemDeactivatedAfterEdit()) { fol->dirty = true; trackEdit(); }
			Row::dragFloat("Max Scale##fol",     &fol->maxScale,     0.01f, 0.01f, 10.f);  if (ImGui::IsItemDeactivatedAfterEdit()) { fol->dirty = true; trackEdit(); }
			Row::dragInt("Seed##fol", &fol->seed, 1);                    if (ImGui::IsItemDeactivatedAfterEdit()) { fol->dirty = true; trackEdit(); }
			// What the renderer does with the layer, not where it grows: no re-scatter.
			EditorWidgets::checkbox("Casts Shadow##fol", &fol->castsShadow); trackEdit();
			EditorWidgets::checkbox("Ambient Occlusion##fol", &fol->contributesAO); trackEdit();
			Row::dragFloat("Shadow Distance##fol", &fol->shadowDistance, 1.0f, 0.0f, 2000.f,
			               fol->shadowDistance > 0.0f ? "%.0f m" : "= Draw Distance"); trackEdit();

			// Where the layer may grow (FoliageLayer::slopeMin ..): all of it decides
			// the scatter, so every edit re-scatters this layer when it is let go.
			EditorWidgets::subHeading("Placement");
			EditorWidgets::helpForKey("Foliage/Placement");
			Row::dragFloat("Slope Min##fol", &fol->slopeMin, 0.005f, 0.0f, 1.0f, "%.2f");
			if (ImGui::IsItemDeactivatedAfterEdit()) { fol->dirty = true; trackEdit(); }
			Row::dragFloat("Slope Max##fol", &fol->slopeMax, 0.005f, 0.0f, 1.0f, "%.2f");
			if (ImGui::IsItemDeactivatedAfterEdit()) { fol->dirty = true; trackEdit(); }
			Row::dragFloat("Height Min##fol", &fol->heightMin, 0.5f, -FoliageLayer::kNoHeightLimit, FoliageLayer::kNoHeightLimit,
			               fol->heightMin > -FoliageLayer::kNoHeightLimit ? "%.1f m" : "no limit");
			if (ImGui::IsItemDeactivatedAfterEdit()) { fol->dirty = true; trackEdit(); }
			Row::dragFloat("Height Max##fol", &fol->heightMax, 0.5f, -FoliageLayer::kNoHeightLimit, FoliageLayer::kNoHeightLimit,
			               fol->heightMax < FoliageLayer::kNoHeightLimit ? "%.1f m" : "no limit");
			if (ImGui::IsItemDeactivatedAfterEdit()) { fol->dirty = true; trackEdit(); }
			{
				static const char* const kWeightItems[] = { "Off", "Layer 0", "Layer 1", "Layer 2", "Layer 3",
				                                            "Layer 4", "Layer 5", "Layer 6", "Layer 7",
				                                            "Layer 8", "Layer 9", "Layer 10", "Layer 11" };
				static_assert(sizeof(kWeightItems) / sizeof(kWeightItems[0]) == kTerrainMaxLayers + 1,
				              "Off plus one entry per paint layer");
				int wl = fol->weightLayer + 1;
				if (Row::combo("Paint Layer##fol", &wl, kWeightItems, kTerrainMaxLayers + 1))
				{
					if (undo) undo->snapshotNow("Foliage Paint Layer");
					fol->weightLayer = wl - 1;
					fol->dirty = true;
				}
			}

			// Farther detail levels (FoliageLayer::lods): a simpler mesh, a thinner
			// layer, the engine's cross card at the far end. The mesh above is the
			// level the camera stands in; none of this re-scatters.
			EditorWidgets::subHeading("Detail Levels");
			EditorWidgets::helpForKey("Foliage/Detail Levels");
			int  removeLod = -1;
			bool sortLods  = false;
			for (size_t k = 0; k < fol->lods.size(); ++k)
			{
				FoliageLod& d = fol->lods[k];
				ImGui::PushID(static_cast<int>(k));
				ImGui::Text("Level %zu", k + 1);
				ImGui::SameLine();
				if (EditorWidgets::smallButton("Cross Card##fol"))
				{
					if (undo) undo->snapshotNow("Foliage Level Cross Card");
					d.meshAssetId = HE::kEngineCrossCardMeshId;
					// The card is an engine FILE: nothing loads it on its own, and a mesh
					// that is not resident draws as the fallback cube without a word. By
					// UUID once the engine folder is scanned, by path before that.
					if (ctx.contentManager && !ctx.contentManager->ensureResident(HE::kEngineCrossCardMeshId)
					    && ctx.contentManager->loadAsset("Engine/Meshes/CrossCard.hasset") != HE::kEngineCrossCardMeshId)
						HE_LOG_WARN(Editor, "Foliage: the engine cross card (Engine/Meshes/CrossCard.hasset) is not "
						                    "available — the level draws the fallback mesh");
				}
				EditorWidgets::helpForLabel("Cross Card##fol");
				ImGui::SameLine();
				if (EditorWidgets::dangerSmallButton("Remove Level##fol")) removeLod = static_cast<int>(k);
				EditorWidgets::helpForLabel("Remove Level##fol");
				EditorWidgets::assetDropSlot(ctx, "Mesh", d.meshAssetId,
						HE::AssetType::StaticMesh, "follodmesh",
						"(none — the layer's mesh, thinned)", "static mesh", /*showClear=*/true);
				EditorWidgets::helpForKey("Foliage/Level Mesh");
				if (EditorWidgets::assetDropSlot(ctx, "Material", d.materialAssetId,
						HE::AssetType::Material, "follodmat",
						"(none — the layer's material)", "material",
						/*showClear=*/true) != EditorWidgets::SlotAction::None
				    && ctx.renderer && d.materialAssetId != HE::UUID{})
					ctx.renderer->InvalidateMaterial(d.materialAssetId);
				EditorWidgets::helpForKey("Foliage/Level Material");
				Row::dragFloat("Level Distance##fol", &d.distance, 1.0f, 0.0f, 2000.f, "from %.0f m"); trackEdit();
				if (ImGui::IsItemDeactivatedAfterEdit()) sortLods = true;
				Row::dragFloat("Level Density##fol", &d.density, 0.01f, 0.0f, 1.0f, "%.2f"); trackEdit();
				if (d.distance >= fol->drawDistance)
					ImGui::TextDisabled("Starts beyond the Draw Distance: never drawn");
				ImGui::PopID();
			}
			if (removeLod >= 0)
			{
				if (undo) undo->snapshotNow("Remove Foliage Level");
				fol->lods.erase(fol->lods.begin() + removeLod);
			}
			// Kept in distance order, the order the list reads in and the file stores.
			if (sortLods)
				std::stable_sort(fol->lods.begin(), fol->lods.end(),
				                 [](const FoliageLod& a, const FoliageLod& b) { return a.distance < b.distance; });
			ImGui::BeginDisabled(fol->lods.size() >= FoliageLayer::kMaxLods);
			if (EditorWidgets::smallButton("Add Level##fol"))
			{
				if (undo) undo->snapshotNow("Add Foliage Level");
				// Halfway out for the first, then halfway from the last level to the edge.
				const float last = fol->lods.empty() ? 0.0f : fol->lods.back().distance;
				FoliageLod d;
				d.distance = std::round(last + (fol->drawDistance - last) * 0.5f);
				fol->lods.push_back(d);
			}
			ImGui::EndDisabled();
			EditorWidgets::helpForLabel("Add Level##fol");
			// The chain from the layer's mesh, kept inside it, and the levels
			// above filled in with distances worked out from their pixel error.
			ImGui::SameLine();
			ImGui::BeginDisabled(fol->meshAssetId == HE::UUID{});
			if (EditorWidgets::smallButton("Generate LODs##fol"))
			{
				AutoLodDialog::Request req;
				req.kind   = AutoLodDialog::Kind::FoliageLayer;
				req.mesh   = fol->meshAssetId;
				req.entity = entity;
				req.layer  = static_cast<int>(folc->activeIndex());
				AutoLodDialog::open(req);
			}
			ImGui::EndDisabled();
			EditorWidgets::helpForLabel("Generate LODs##fol");
			// A picture of the plant on a cross card as the far level (Impostor.h).
			ImGui::SameLine();
			ImGui::BeginDisabled(fol->meshAssetId == HE::UUID{});
			if (EditorWidgets::smallButton("Bake Impostor##fol"))
			{
				AutoLodDialog::Request req;
				req.kind   = AutoLodDialog::Kind::FoliageLayer;
				req.mesh   = fol->meshAssetId;
				req.entity = entity;
				req.layer  = static_cast<int>(folc->activeIndex());
				const AutoLodDialog::Outcome r = AutoLodDialog::bakeImpostor(ctx, req, AutoLodDialog::options());
				HE::Ed::notify(r.ok ? HE::Ed::NoteLevel::Info : HE::Ed::NoteLevel::Important,
				               r.ok ? "Impostor baked" : "Impostor not baked", r.message);
				if (r.ok) trackEdit();
			}
			ImGui::EndDisabled();
			EditorWidgets::helpForLabel("Bake Impostor##fol");
			if (!fol->lods.empty())
			{
				Row::dragFloat("Level Hysteresis##fol", &fol->lodHysteresis, 0.1f, 0.0f, 50.f, "%.1f m"); trackEdit();
			}
			ImGui::Separator();
			ImGui::Text("Instances: %zu", fol->cachedInstances.size());
			if (ImGui::Button("Regenerate")) { folc->dirty = true; trackEdit(); }
			// The painted density mask is authored in Landscape mode's Foliage
			// brush; here it is only reported and, if need be, dropped.
			if (fol->densityMask.empty())
				ImGui::TextDisabled("Mask: none (uniform) — paint one in Landscape mode");
			else
			{
				ImGui::Text("Mask: %u x %u, %.0f %% of the landscape",
				            fol->maskRes, fol->maskRes, FoliagePaint::coverage(*fol) * 100.0f);
				ImGui::SameLine();
				if (EditorWidgets::dangerSmallButton("Reset Mask##fol"))
				{
					if (undo) undo->snapshotNow();
					FoliagePaint::clearMask(*fol);
				}
				EditorWidgets::helpForLabel("Reset Mask##fol");
			}
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<FoliageComponent>(entity); }
	}

	// ── LOD ──────────────────────────────────────────────────────────────────
	if (auto* lod = registry.try_get<LODComponent>(entity))
	{
		if (componentHeader("LOD", true, removed))
		{
			// No wrap guard in this section, deliberately. Every line here is a
			// row assembled with SameLine — "LOD 0", an 80 px distance field, the
			// mesh id, a Remove button — and none of it is a sentence. With a wrap
			// position pushed, the trailing id was left with whatever the field and
			// the two gaps had not used, so below roughly 280 px of content width it
			// dropped onto a line of its own and every LOD level became two rows of a
			// list whose whole point is to be scanned at a glance. The id is a
			// diagnostic; clipped at the panel edge it costs the reader nothing they
			// were reading the list for.
			ImGui::Text("Levels: %zu   Active: %u", lod->levels.size(), lod->current);
			ImGui::Spacing();
			for (int li = 0; li < static_cast<int>(lod->levels.size()); ++li)
			{
				auto& lvl = lod->levels[static_cast<size_t>(li)];
				ImGui::PushID(li);
				ImGui::Text("LOD %d", li);
				ImGui::SameLine();
				char distBuf[32];
				std::snprintf(distBuf, sizeof(distBuf), "%.1f", lvl.maxDistance);
				ImGui::SetNextItemWidth(80.f);
				if (ImGui::InputText("##maxDist", distBuf, sizeof(distBuf),
				                     ImGuiInputTextFlags_EnterReturnsTrue))
				{
					lvl.maxDistance = std::strtof(distBuf, nullptr);
					trackEdit();
				}
				ImGui::SameLine();
				ImGui::TextDisabled("UUID %llx", static_cast<unsigned long long>(lvl.meshId.hi));
				if (EditorWidgets::removeButton("Remove##lodlvl")) { lod->levels.erase(lod->levels.begin() + li); trackEdit(); --li; }
				ImGui::PopID();
			}
			if (ImGui::Button("+ Level")) { lod->levels.push_back({}); trackEdit(); }
			// Simpler versions of the mesh (kept inside its asset), filled in here with the
			// distance each one is good enough from. LOD 0 stays the entity's own mesh.
			ImGui::SameLine();
			if (EditorWidgets::button("Generate LODs##lod"))
			{
				AutoLodDialog::Request req;
				req.kind   = AutoLodDialog::Kind::Entity;
				req.entity = entity;
				AutoLodDialog::open(req);
			}
			EditorWidgets::helpForLabel("Generate LODs##lod");
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<LODComponent>(entity); }
	}

	// ── UI Canvas ───────────────────────────────────────────────────────────
	if (auto* cv = registry.try_get<UICanvasComponent>(entity))
	{
		if (componentHeader("UI Canvas", true, removed))
		{
			Row::dragFloat("Width##cv",  &cv->width,  1.0f, 1.0f, 7680.0f); trackEdit();
			Row::dragFloat("Height##cv", &cv->height, 1.0f, 1.0f, 4320.0f); trackEdit();
			// World Space is authored data with no reader anywhere in the engine:
			// every canvas is drawn in screen space. Offering it as a choice
			// promises something that does not happen, so the entry is disabled —
			// but still shown, so a scene that already carries the value can be
			// switched back. Hand-rolled instead of Row::comboZ because only the
			// one entry is disabled; snapshotNow() rather than trackEdit() because
			// the last-item state after EndCombo is the popup's, not the combo's.
			const bool worldSpace = (cv->renderMode == UIRenderMode::WorldSpace);
			ImGui::TextUnformatted("Render Mode");
			ImGui::SetNextItemWidth(-FLT_MIN);
			if (ImGui::BeginCombo("##cvmode", worldSpace ? "World Space" : "Screen Space"))
			{
				if (ImGui::Selectable("Screen Space", !worldSpace) && worldSpace)
				{
					if (undo) undo->snapshotNow();
					cv->renderMode = UIRenderMode::ScreenSpace;
				}
				ImGui::BeginDisabled();
				ImGui::Selectable("World Space", worldSpace);
				ImGui::EndDisabled();
				if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
					ImGui::SetTooltip("Not supported yet — canvases are drawn in screen space.");
				ImGui::EndCombo();
			}
			EditorWidgets::checkbox("Active##cv", &cv->active); trackEdit();
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<UICanvasComponent>(entity); }
	}

	// ── UI Element ──────────────────────────────────────────────────────────
	if (auto* el = registry.try_get<UIElementComponent>(entity))
	{
		if (componentHeader("UI Element", true, removed))
		{
			Row::dragFloat2("Position##el", glm::value_ptr(el->position), 1.0f); trackEdit();
			Row::dragFloat2("Size##el",     glm::value_ptr(el->size),     1.0f, 0.0f, 10000.0f); trackEdit();
			Row::dragFloat2("Pivot##el",    glm::value_ptr(el->pivot),    0.01f, 0.0f, 1.0f); trackEdit();
			Row::dragFloat("Rotation##el",  &el->rotation, 0.5f); trackEdit();
			int anch = static_cast<int>(el->anchor);
			const char* anchNames = "Top Left\0Top Center\0Top Right\0"
			                        "Mid Left\0Mid Center\0Mid Right\0"
			                        "Bot Left\0Bot Center\0Bot Right\0";
			if (Row::comboZ("Anchor##el", &anch, anchNames)) {
				el->anchor = static_cast<UIAnchor>(anch); trackEdit();
			}
			Row::dragInt("Layer##el",  &el->layer, 1); trackEdit();
			EditorWidgets::checkbox("Active##el", &el->active); trackEdit();
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<UIElementComponent>(entity); }
	}

	// ── UI Text ─────────────────────────────────────────────────────────────
	if (auto* txt = registry.try_get<UITextComponent>(entity))
	{
		if (componentHeader("UI Text", true, removed))
		{
			char buf[256];
			strncpy(buf, txt->text.c_str(), sizeof(buf) - 1); buf[sizeof(buf)-1] = '\0';
			if (Row::inputText("Text##txt", buf, sizeof(buf))) { txt->text = buf; trackEdit(); }
			Row::dragFloat("Font Size##txt", &txt->fontSize, 0.5f, 4.0f, 256.0f); trackEdit();
			Row::colorEdit4("Color##txt",    glm::value_ptr(txt->color)); trackEdit();
			if (assetPathSlot(ctx, "Font##txt", txt->font, "uitext", HE::AssetType::Font)) trackEdit();
			ImGui::TextDisabled("Empty = default UI font.");
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<UITextComponent>(entity); }
	}

	// ── UI Image ─────────────────────────────────────────────────────────────
	if (auto* img = registry.try_get<UIImageComponent>(entity))
	{
		if (componentHeader("UI Image", true, removed))
		{
			Row::colorEdit4("Tint##img", glm::value_ptr(img->tint)); trackEdit();
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<UIImageComponent>(entity); }
	}

	// ── UI Button ───────────────────────────────────────────────────────────
	if (auto* btn = registry.try_get<UIButtonComponent>(entity))
	{
		if (componentHeader("UI Button", true, removed))
		{
			Row::colorEdit4("Normal##btn",  glm::value_ptr(btn->normalColor)); trackEdit();
			Row::colorEdit4("Hovered##btn", glm::value_ptr(btn->hoveredColor)); trackEdit();
			Row::colorEdit4("Pressed##btn", glm::value_ptr(btn->pressedColor)); trackEdit();
			char buf[128];
			strncpy(buf, btn->onClickFunction.c_str(), sizeof(buf)-1); buf[sizeof(buf)-1] = '\0';
			if (Row::inputText("OnClick##btn", buf, sizeof(buf))) { btn->onClickFunction = buf; trackEdit(); }
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<UIButtonComponent>(entity); }
	}

	// ── World Widget ────────────────────────────────────────────────────────
	if (auto* ww = registry.try_get<WorldWidgetComponent>(entity))
	{
		if (componentHeader("World Widget", true, removed))
		{
			if (assetPathSlot(ctx, "Widget##ww", ww->widgetAsset, "ww", HE::AssetType::Widget)) trackEdit();
			Row::dragFloat3("Offset##ww", &ww->offset.x, 0.05f); trackEdit();
			Row::dragFloat("Pixels Per Metre##ww", &ww->pixelsPerMetre, 1.0f, 8.0f, 4096.0f, "%.0f px"); trackEdit();
			EditorWidgets::checkbox("Face Camera##ww", &ww->faceCamera); trackEdit();
			EditorWidgets::checkbox("Lit##ww", &ww->lit); trackEdit();
			Row::dragFloat("Max Distance##ww", &ww->maxDistance, 0.5f, 0.0f, 100000.0f, "%.1f m"); trackEdit();
			EditorWidgets::checkbox("Visible##ww", &ww->visible); trackEdit();
			hint("Shown while the game runs, as a plate in the scene: smaller with "
			     "distance, and hidden by what stands in front.");
		}
		if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<WorldWidgetComponent>(entity); }
	}

	// ── Replication ─────────────────────────────────────────────────────────
	// The category EVERY entity has, and the one tick that is the whole opt-in
	// (docs/gameplay-replication-plan.md §8.1). Before this, sharing an entity
	// meant knowing that a component called "Network" existed and finding it in
	// the Add Component menu; now the question "is this thing on the wire?" is
	// answered in the same place for every entity, whether the answer is yes or
	// no. The menu entry is gone for exactly that reason. Drawn LAST, after every
	// component the entity has, so it sits in the same place on every entity
	// instead of between whichever components happen to be there.
	//
	// Turning it ON emplaces a NetworkComponent with defaults. Turning it OFF
	// KEEPS the component with replicates = false, so the radius and the limits
	// survive and a second click restores them; Remove Component (offered only
	// while there is one) is how you really get rid of it.
	//
	// In the silent modes it behaves like every other component: the class
	// tab's tree lists what the entity HAS, not the category every entity is
	// offered, and removeComponent removes what is there.
	{
		auto* nc = registry.try_get<NetworkComponent>(entity);
		if (nc || !quiet)
		{
			if (componentHeader("Replication", nc != nullptr, removed))
			{
				bool on = nc && nc->replicates;
				if (EditorWidgets::checkbox("Replicates", &on))
				{
					if (!nc)
					{
						nc = &registry.emplace<NetworkComponent>(entity);
						structuralChange = true;
					}
					nc->replicates = on;
				}
				trackEdit();
				if (nc && nc->replicates)
				{
					// netId and owner are deliberately not here: the server hands them
					// out per session, and a number typed in the editor would be a
					// stale claim the next session overrides — the same reason the
					// serializer leaves them out.
					Row::dragFloat("Relevance Radius", &nc->relevanceRadius, 1.0f, 0.0f, 100000.0f, "%.0f m"); trackEdit();
					EditorWidgets::checkbox("Replicate Transform", &nc->replicateTransform); trackEdit();
					// The two anti-cheat limits. Drawn AFTER the two levers because they
					// only mean something once the entity is on the wire at all, and a
					// 0 in either is the ordinary case, explained in the tooltip.
					Row::dragFloat("Max Speed",          &nc->maxSpeed,         0.1f, 0.0f, 1000.0f, "%.1f m/s"); trackEdit();
					Row::dragFloat("Max Vertical Speed", &nc->maxVerticalSpeed, 0.1f, 0.0f, 1000.0f, "%.1f m/s"); trackEdit();
					if (nc->maxSpeed <= 0.0f)
					{
						if (const auto* mv = registry.try_get<MovementComponent>(entity))
							ImGui::TextDisabled("Max Speed 0: checked against Movement's %.1f m/s.", mv->maxSpeed);
						else
							ImGui::TextDisabled("%s", "Max Speed 0 and no Movement — horizontal speed is not checked.");
					}
				}
				else if (nc)
				{
					// The component is still there, which is the whole point of
					// switching off rather than removing — say so, or the kept
					// radius looks like it was lost.
					ImGui::TextDisabled("%s", "Off. The settings below are kept and come back with it.");
				}
			}
			if (removed) { if (undo) undo->snapshotNow(removeLabel.c_str()); registry.remove<NetworkComponent>(entity); }
		}
	}

	// ── Add Component ───────────────────────────────────────────────────────
	// Not for the World root — it only carries the scene's Environment, no
	// arbitrary components (and the built-in sun/moon are managed automatically).
	// Skipped when a single component is in focus (the button belongs to the
	// entity, not to the component being edited) and, obviously, while collecting.
	if (!quiet && !only && !world.isBuiltin(entity))
	{
		ImGui::Spacing();
		ImGui::Separator();
		ImGui::Spacing();
		const float buttonW = 180.0f;
		ImGui::SetCursorPosX((ImGui::GetContentRegionAvail().x - buttonW) * 0.5f
		                     + ImGui::GetCursorPosX());
		if (ImGui::Button("Add Component", ImVec2(buttonW, 0)))
			ImGui::OpenPopup("##add_component");
		// The most important control in the panel for anyone who has not built a
		// scene before: an entity is nothing until it is given components, and
		// nothing on screen says so.
		EditorWidgets::helpForKey("details.add-component");

		if (ImGui::BeginPopup("##add_component"))
		{
			if (addComponentMenu(world, entity, undo)) structuralChange = true;
			ImGui::EndPopup();
		}
	}
	return structuralChange;

#else
	(void)ctx; (void)world; (void)entity; (void)undo; (void)only; (void)collect;
	(void)removeMatching;
	return false;
#endif // HE_IMGUI_ENABLED
}

// The Add Component menu's ITEMS, inside a popup the caller has already opened.
// Split out so the Details panel's button and the class tab's component tree
// offer the same list — two copies of a forty-entry menu would part ways the
// first time a component was added to one of them.
//
// Returns whether something was actually added. A caller that tracks unsaved
// changes cannot infer it: this runs inside a POPUP, which is its own ImGui
// window, so the usual "was any item active in my child window" heuristic never
// sees it — and a component added but not marked dirty is a component silently
// lost when the tab closes.
#ifdef HE_IMGUI_ENABLED
namespace
{
// ── The Add Component catalogue ─────────────────────────────────────────────
// One row per component the menu offers, in groups. The menu used to be a
// single flat list of twenty-eight rows in no particular order — Nav Mesh
// between Skeletal Mesh and Material, Save State between Joint and Script —
// which is a list you read top to bottom every time, because there is no
// second way to find anything in it. Now it is seven groups of two to ten,
// and a search box above them for the people who already know the name.
//
// `has`/`add` are what the old templated lambda did, lifted into function
// pointers so the rows can sit in a table the two menu shapes (grouped and
// filtered) walk without either owning the list.
struct AddRow
{
	const char* label;
	bool (*has)(entt::registry&, Entity);
	void (*add)(entt::registry&, Entity);
	// Offered only where there is a skeleton to act on: a state machine,
	// root motion, animation layers and IK all read a SkeletalMeshComponent's
	// pose, and on an entity without one they would do nothing, silently.
	// It used to be that these rows simply did not appear; now the group is
	// there and greyed, and the tooltip says what it is waiting for.
	bool needsSkeleton = false;
};

template <typename T>
constexpr AddRow addRow(const char* label, bool needsSkeleton = false)
{
	return { label,
	         [](entt::registry& r, Entity e) { return r.all_of<T>(e); },
	         [](entt::registry& r, Entity e) { r.emplace<T>(e); },
	         needsSkeleton };
}

struct AddGroup
{
	const char*   label;
	const AddRow* rows;
	int           count;
};

constexpr AddRow kTransformRows[] = {
	addRow<TransformComponent>("Transform"),
	addRow<Transform2DComponent>("Transform 2D"),
};
constexpr AddRow kRenderingRows[] = {
	addRow<MeshComponent>("Mesh"),
	addRow<SkeletalMeshComponent>("Skeletal Mesh"),
	addRow<MaterialComponent>("Material"),
	addRow<LightComponent>("Light"),
	addRow<DecalComponent>("Decal"),
	addRow<ParticleSystemComponent>("Particle System"),
	addRow<FoliageComponent>("Foliage"),
	addRow<LandscapeWorldComponent>("Tile Landscape"),
	addRow<LandscapeStampComponent>("Landscape Stamp"),
	addRow<LODComponent>("LOD"),
	addRow<RopeComponent>("Rope"),
	addRow<SplineComponent>("Spline"),
	addRow<TrailComponent>("Trail"),
	addRow<WaterObstacleComponent>("Water Obstacle"),
};
constexpr AddRow kPhysicsRows[] = {
	addRow<RigidBodyComponent>("Rigid Body"),
	addRow<ColliderComponent>("Collider"),
	addRow<JointComponent>("Joint"),
};
// A state machine animates a SKELETON, so it is offered exactly where there
// is one — not on an arbitrary entity, and not nowhere. It used to be left
// out with a note that it is "set up through its owning asset workflow
// instead"; that workflow does not add it, and a scene that did not already
// carry one could never get one. Root motion, layers and IK follow the same
// rule for the same reason; each defaults to "does nothing until asked".
constexpr AddRow kAnimationRows[] = {
	addRow<AnimatorStateMachineComponent>("Animator State Machine", true),
	addRow<RootMotionComponent>("Root Motion", true),
	addRow<AnimationLayerComponent>("Animation Layers", true),
	addRow<IkComponent>("Inverse Kinematics", true),
	// Unlike the rows above, on ANY entity: a cutscene's owner is usually an
	// empty trigger or level object, and its actors are bindings in the asset.
	addRow<SequencePlayerComponent>("Sequence Player"),
};
constexpr AddRow kGameplayRows[] = {
	addRow<CameraComponent>("Camera"),
	// A rig aims a camera, so it brings one along. Adding it alone left people
	// with a component that silently did nothing, on an entity that could not
	// be a camera in the first place.
	{ "Camera Rig",
	  [](entt::registry& r, Entity e) { return r.all_of<CameraRigComponent>(e); },
	  [](entt::registry& r, Entity e)
	  {
	      if (!r.all_of<CameraComponent>(e)) r.emplace<CameraComponent>(e);
	      r.emplace_or_replace<CameraRigComponent>(e);
	  } },
	addRow<MovementComponent>("Movement"),
	// Offered in EVERY project. It used to be gated on Lua/Python, because back
	// then the slot only took a .lua/.py asset and a HorizonCode project drove
	// entities through the player and level graphs instead. That stopped being
	// true when the same slot learned to carry a HorizonCode CLASS (see the
	// Script panel above): putting a class on an entity is now the ordinary way
	// to give it logic, and the gate was hiding exactly the component you need.
	addRow<ScriptComponent>("Script"),
	addRow<SaveStateComponent>("Save State"),
	addRow<StreamingComponent>("Streaming"),
	addRow<MobilityComponent>("Mobility"),
	addRow<TagComponent>("Tags"),
	addRow<WorldWidgetComponent>("World Widget"),
};
constexpr AddRow kNavigationRows[] = {
	addRow<NavMeshComponent>("Nav Mesh"),
	addRow<NavAgentComponent>("Nav Agent"),
};
constexpr AddRow kAudioRows[] = {
	addRow<AudioSourceComponent>("Audio Source"),
	addRow<AudioListenerComponent>("Audio Listener"),
};

// Animator / Animator Blend / Property Animator, Character Controller, and the
// UI components are intentionally not offered here — they're meaningless
// bolted onto an arbitrary entity and are set up through their owning asset
// workflow instead (Skeletal Mesh editor tab, the player/character setup, the
// UI Widget designer). The component types and their Inspector panels above
// still work for entities that already carry them (e.g. older scenes).
constexpr AddGroup kAddGroups[] = {
	{ "Transform",  kTransformRows,  static_cast<int>(std::size(kTransformRows))  },
	{ "Rendering",  kRenderingRows,  static_cast<int>(std::size(kRenderingRows))  },
	{ "Physics",    kPhysicsRows,    static_cast<int>(std::size(kPhysicsRows))    },
	{ "Animation",  kAnimationRows,  static_cast<int>(std::size(kAnimationRows))  },
	{ "Gameplay",   kGameplayRows,   static_cast<int>(std::size(kGameplayRows))   },
	{ "Navigation", kNavigationRows, static_cast<int>(std::size(kNavigationRows)) },
	{ "Audio",      kAudioRows,      static_cast<int>(std::size(kAudioRows))      },
};

// Case-insensitive "needle somewhere in haystack" — the same test the Outliner
// and Content Browser searches apply, so typing "mesh" finds Mesh, Skeletal
// Mesh and Nav Mesh alike. The needle comes already lowered: the caller tests
// every row against the same one.
bool labelMatches(const char* label, const std::string& loweredNeedle)
{
	if (loweredNeedle.empty()) return true;
	std::string hay(label);
	std::transform(hay.begin(), hay.end(), hay.begin(), [](unsigned char c) { return std::tolower(c); });
	return hay.find(loweredNeedle) != std::string::npos;
}
} // namespace
#endif // HE_IMGUI_ENABLED

bool addComponentMenu(HorizonWorld& world, Entity entity, EditorUndo* undo)
{
	return addComponentMenu(world, std::vector<Entity>{ entity }, undo);
}

bool addComponentMenu(HorizonWorld& world, const std::vector<Entity>& entities, EditorUndo* undo)
{
#ifdef HE_IMGUI_ENABLED
	auto& registry = world.registry();
	// The entities the menu acts on: the caller's, minus what cannot take a
	// component (the built-ins) or no longer exists.
	std::vector<Entity> targets;
	targets.reserve(entities.size());
	for (const Entity e : entities)
		if (registry.valid(e) && !world.isBuiltin(e)) targets.push_back(e);
	if (targets.empty()) return false;
	bool added = false;

	// Per row, over every target: a row is offered while at least one target
	// lacks it, and adding it gives it to each target that does — so with
	// several entities selected, a component only some of them carry is here
	// too, and one click completes the set. The skeleton rows are enabled only
	// when every target that would receive one has a skeleton; adding to half
	// of them without a word is worse than a greyed row whose tooltip says why.
	auto anyLacks = [&](const AddRow& row)
	{
		for (const Entity e : targets)
			if (!row.has(registry, e)) return true;
		return false;
	};
	auto rowEnabled = [&](const AddRow& row)
	{
		if (!row.needsSkeleton) return true;
		for (const Entity e : targets)
			if (!row.has(registry, e) && !registry.all_of<SkeletalMeshComponent>(e)) return false;
		return true;
	};
	// The group headings below are looked up under this scope ("Add
	// Component/Rendering"), not under whichever component section happened to
	// be drawn last — this menu belongs to the entity, not to a component.
	HE::Ed::Help::Scope helpScope("Add Component");

	// ── Search ──────────────────────────────────────────────────────────────
	// Typing replaces the groups with a flat list of what matches, across all
	// of them: the groups are for the reader who is browsing, the box for the
	// one who already knows the name. Cleared whenever the popup opens, so a
	// search typed for one entity does not greet the next.
	static std::string s_filter;
	if (ImGui::IsWindowAppearing())
	{
		s_filter.clear();
		ImGui::SetKeyboardFocusHere();
	}
	ImGui::SetNextItemWidth(220.0f);
	const bool submitted = ImGui::InputTextWithHint("##add_component_filter", "Search components",
	                                                &s_filter, ImGuiInputTextFlags_EnterReturnsTrue);
	EditorWidgets::helpForKey("details.add-component-search");
	// Enter with a search typed adds the first row that matches — the keyboard
	// path: type "rig", Enter, done.
	const bool addFirstMatch = submitted && !s_filter.empty();
	ImGui::Separator();

	// What the clipboard holds comes next, named: "Paste Component (Light)".
	// A component the entity already has is overwritten rather than doubled —
	// the scene format allows one of each — which the tooltip says. The label
	// is built at run time, so the help is asked for by key.
	if (s_filter.empty())
	{
		const std::string clip = clipboardComponentKey();
		if (const char* label = clip.empty() ? nullptr : componentLabelForKey(clip.c_str()))
		{
			char item[128];
			std::snprintf(item, sizeof(item), "Paste Component (%s)", label);
			if (ImGui::MenuItem(item))
			{
				if (undo) undo->snapshotNow();
				// Onto every target, under the one snapshot above — one undo
				// takes the paste off all of them.
				if (const char* text = ImGui::GetClipboardText())
					for (const Entity e : targets)
						if (SceneSerializer{}.importComponentText(world, e, text)) added = true;
				ImGui::CloseCurrentPopup();
			}
			EditorWidgets::helpForKey("details.paste-component");
			ImGui::Separator();
		}
	}

	// One row. A component every target already has is not offered — the
	// scene format allows one of each. Returns whether it was added.
	// `aside` is drawn dimmed at the row's right edge, where a menu would put
	// the shortcut — the search view puts the group there.
	auto drawRow = [&](const AddRow& row, const char* aside, bool pressedByKeyboard) -> bool
	{
		if (!anyLacks(row)) return false;
		const bool enabled = rowEnabled(row);
		const bool pressed = ImGui::MenuItem(row.label, aside, false, enabled) || (pressedByKeyboard && enabled);
		// The component's own entry, on its row — what it IS, before it is added.
		{
			char key[96];
			std::snprintf(key, sizeof(key), "Component/%s", row.label);
			EditorWidgets::helpForKey(key);
		}
		if (!pressed) return false;
		// One snapshot for the whole batch, so one undo takes the component
		// off every entity it was just given to.
		if (undo) undo->snapshotNow();
		for (const Entity e : targets)
			if (!row.has(registry, e)) row.add(registry, e);
		ImGui::CloseCurrentPopup();
		return true;
	};

	if (s_filter.empty())
	{
		// ── Browsing: one submenu per group ─────────────────────────────────
		for (const AddGroup& g : kAddGroups)
		{
			// A group whose rows are all on the entity already has nothing to
			// offer and is left out, like its rows would be. The skeleton group
			// is the exception: greyed rather than gone, so the reader learns
			// what it needs instead of wondering where animation went.
			bool anyLeft = false, enabled = false;
			for (int i = 0; i < g.count; ++i)
			{
				if (!anyLacks(g.rows[i])) continue;
				anyLeft = true;
				if (rowEnabled(g.rows[i])) enabled = true;
			}
			if (!anyLeft) continue;
			if (ImGui::BeginMenu(g.label, enabled))
			{
				for (int i = 0; i < g.count; ++i)
					if (drawRow(g.rows[i], nullptr, false)) added = true;
				ImGui::EndMenu();
			}
			// After the menu, hover-gated: a greyed group explains itself.
			EditorWidgets::helpForLabel(g.label);
		}
	}
	else
	{
		// ── Searching: the hits, flat, each with its group beside it ────────
		int  hits  = 0;
		bool first = true;
		std::string loweredFilter = s_filter;
		std::transform(loweredFilter.begin(), loweredFilter.end(), loweredFilter.begin(),
		               [](unsigned char c) { return std::tolower(c); });
		for (const AddGroup& g : kAddGroups)
			for (int i = 0; i < g.count; ++i)
			{
				const AddRow& row = g.rows[i];
				if (!anyLacks(row) || !labelMatches(row.label, loweredFilter)) continue;
				++hits;
				// The group beside the hit: "Mesh" and "Nav Mesh" are told
				// apart by where they live as much as by their names.
				if (drawRow(row, g.label, first && addFirstMatch)) added = true;
				first = false;
			}
		if (hits == 0)
			ImGui::TextDisabled("No component matches.");
	}
	return added;

#else
	(void)world; (void)entities; (void)undo;
	return false;
#endif // HE_IMGUI_ENABLED
}

// ── Public wrappers ─────────────────────────────────────────────────────────
bool renderFor(AppContext& ctx, HorizonWorld& world, Entity entity, EditorUndo* undo,
               const char* onlyComponent)
{
	return renderForImpl(ctx, world, entity, undo, onlyComponent, nullptr);
}

std::string clipboardComponentKey()
{
#ifdef HE_IMGUI_ENABLED
	const char* text = ImGui::GetClipboardText();
	return text ? SceneSerializer::componentKeyOfText(text) : std::string();
#else
	return {};
#endif
}

void listComponents(AppContext& ctx, HorizonWorld& world, Entity entity,
                    std::vector<std::string>& out)
{
	renderForImpl(ctx, world, entity, nullptr, nullptr, &out);
}

void removeComponent(AppContext& ctx, HorizonWorld& world, Entity entity,
                     const char* label, EditorUndo* undo)
{
	if (!label || !*label) return;
	renderForImpl(ctx, world, entity, undo, label, nullptr, /*removeMatching=*/true);
}

} // namespace InspectorPanel
