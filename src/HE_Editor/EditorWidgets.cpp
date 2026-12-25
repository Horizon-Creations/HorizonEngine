#include "EditorWidgets.h"
#include "EditorApplication.h"      // AppContext
#include "EditorHelp.h"             // findKey — a slot with an entry of its own
#include "EditorUndo.h"
#include "HcEditorUtil.h"           // listAssets + the picker's search filter
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <Diagnostics/Logger.h>
#include <UIWidget/UIElement.h>      // UICursor
#include <imgui_internal.h>         // OpenPopupStack — which windows are modal
#include <misc/cpp/imgui_stdlib.h>   // InputText over a std::string (picker search)
#include <SDL3/SDL.h>
#include <algorithm>
#include <cfloat>
#include <cstdarg>
#include <cstring>
#include <string>

namespace EditorWidgets
{
namespace
{
	// "Is this UUID a loaded asset of `want`, and what is it called?" — the typed
	// getters are exactly the per-slot checks the copies used (getStaticMesh(id)
	// != nullptr and friends), so which drops are accepted is unchanged. Types
	// with no typed getter fall back to the type index, which is what the graph
	// panels' copies already used.
	bool resolveAsset(ContentManager& cm, HE::UUID id, HE::AssetType want, std::string* nameOut)
	{
		const auto take = [&](const auto* asset)
		{
			if (asset && nameOut) *nameOut = asset->name;
			return asset != nullptr;
		};
		switch (want)
		{
			case HE::AssetType::StaticMesh:           return take(cm.getStaticMesh(id));
			case HE::AssetType::SkeletalMesh:         return take(cm.getSkeletalMesh(id));
			case HE::AssetType::Material:             return take(cm.getMaterial(id));
			case HE::AssetType::Audio:                return take(cm.getAudio(id));
			case HE::AssetType::AnimationClip:        return take(cm.getAnimationClip(id));
			case HE::AssetType::PropertyAnimClip:     return take(cm.getPropertyAnimClip(id));
			case HE::AssetType::ParticleSystem:       return take(cm.getParticleGraph(id));
			case HE::AssetType::AnimatorStateMachine: return take(cm.getAnimatorStateMachine(id));
			// The fallback below would accept a bone mask too, via the type index —
			// but it never fills nameOut, so the slot would show an accepted asset
			// with no name on it. A typed getter exists; it belongs here.
			case HE::AssetType::BoneMask:             return take(cm.getBoneMask(id));
			case HE::AssetType::BlendSpace:           return take(cm.getBlendSpace(id));
			case HE::AssetType::Sequence:             return take(cm.getSequence(id));
			case HE::AssetType::LandscapeFoliageLayer: return take(cm.getLandscapeFoliageLayer(id));
			case HE::AssetType::CameraShake:          return take(cm.getCameraShake(id));
			case HE::AssetType::StringTable:          return take(cm.getStringTable(id));
			default:                                  return cm.assetType(id) == want;
		}
	}

	// ── Asset-picker popup state ─────────────────────────────────────────────
	// One popup is open at a time (ImGui guarantees it for a popup opened from
	// an item), so one set of these is enough — keyed by the slot's id suffix so
	// a stale list can never be drawn under a different slot's popup.
	std::string                        s_pickerOwner;
	std::vector<HcEditorUtil::ClassRef> s_pickerItems;
	std::string                        s_pickerQuery;
	bool                               s_pickerFocus = false;
	// The rows the query lets through, as indices into s_pickerItems. Refiltered
	// when the query changes, not per frame: the filter lowercases label and path
	// of every asset, a few thousand allocations on a big project, which a
	// keystroke can afford and sixty frames a second cannot (EDT-910).
	std::vector<int>                   s_pickerShown;
	std::string                        s_pickerShownQuery;
	bool                               s_pickerShownValid = false;
}

AssetDrop acceptAssetDrop(AppContext& ctx, HE::AssetType want, const char* rejectNoun)
{
	AssetDrop drop;
	if (!ImGui::BeginDragDropTarget()) return drop;

	if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("HE_ASSET_PATH"); p && ctx.contentManager)
	{
		// The payload is the absolute path the Content Browser dragged. Assets are
		// addressed by content-root-relative path (or the reserved "Engine/" one);
		// anything outside both roots resolves to empty and is not an asset at all.
		const std::string rel = ctx.contentManager->toContentRelativePath(
			static_cast<const char*>(p->Data));
		const HE::UUID id = rel.empty() ? HE::UUID{} : ctx.contentManager->loadAsset(rel);
		if (id != HE::UUID{} && resolveAsset(*ctx.contentManager, id, want, nullptr))
		{
			drop.id      = id;
			drop.relPath = rel;
		}
		else if (rejectNoun)
		{
			HE_LOG_WARN(Editor, "%s",
				(std::string("Editor: dropped asset is not a ") + rejectNoun).c_str());
		}
	}
	ImGui::EndDragDropTarget();
	return drop;
}

SlotAction assetDropSlot(AppContext& ctx, const char* label, HE::UUID& target,
                         HE::AssetType want, const char* idSuffix,
                         const char* emptyText, const char* rejectNoun,
                         bool showClear, bool undo, const char* helpKey)
{
	// Slot text: the asset's name when it resolves, the caller's hint when the
	// slot is empty, and "(not loaded)" for a reference whose asset is gone —
	// the state that tells the user the scene points at a deleted/renamed asset.
	std::string shown;
	if (target == HE::UUID{})
		shown = emptyText;
	else if (!ctx.contentManager || !resolveAsset(*ctx.contentManager, target, want, &shown))
		shown = "(not loaded)";

	// In the Details panel's label column the name sits left and the slot fills
	// the control column (less the Clear button), like the rows around it.
	bool  inlineSlot = false;
	float slotWidth  = 0.0f;
	if (label)
	{
		inlineSlot = Row::labelCell(label);
		if (!inlineSlot)
		{
			ImGui::TextUnformatted(label);
			ImGui::SameLine();
		}
		else
		{
			slotWidth = ImGui::GetContentRegionAvail().x;
			if (showClear && target != HE::UUID{})
				slotWidth -= ImGui::CalcTextSize("Clear").x + ImGui::GetStyle().FramePadding.x * 2.0f
				           + ImGui::GetStyle().ItemSpacing.x;
		}
	}

	SlotAction action = SlotAction::None;
	const std::string popupId = std::string("##pickasset_") + idSuffix;

	// The slot button now OPENS A PICKER as well as accepting a drop. Dropping
	// was the only way to fill a slot, and a drop needs a Content Browser to
	// drag from — which the asset tabs (the HorizonCode class Viewport, the
	// widget designer) do not have next to them, since they fill the whole tab
	// area. In those panels an empty Mesh slot was simply unfillable.
	if (ImGui::Button((shown + "##" + idSuffix).c_str(),
	                  inlineSlot ? ImVec2(std::max(slotWidth, 40.0f), 0.0f) : ImVec2(0.0f, 0.0f)))
	{
		// Scanned once, when the popup opens: the walk sniffs every .hasset
		// header under both content roots, which is fine once and wasteful
		// sixty times a second.
		s_pickerOwner = idSuffix ? idSuffix : "";
		s_pickerItems = HcEditorUtil::listAssets(ctx.contentManager, want);
		s_pickerQuery.clear();
		s_pickerShownValid = false;
		s_pickerFocus = true;
		ImGui::OpenPopup(popupId.c_str());
	}
	// A slot with an entry of its own explains itself through the help queue (drawn at
	// the frame's end, after the delay); the generic line is for the rest. Not "if the
	// queue took it": before the delay has passed the queue says no, and the generic
	// line would flash up first and then be replaced.
	if (helpKey && HE::Ed::Help::findKey(helpKey))
		helpForKey(helpKey);
	else if (ImGui::IsItemHovered())
		ImGui::SetTooltip("Click to pick an asset, or drop one from the Content Browser");

	if (const AssetDrop drop = acceptAssetDrop(ctx, want, rejectNoun))
	{
		if (undo && ctx.undoSys) ctx.undoSys->snapshotNow("Assign Asset");
		target = drop.id;
		action = SlotAction::Assigned;
	}

	if (ImGui::BeginPopup(popupId.c_str()))
	{
		ImGui::SetNextItemWidth(280.0f);
		if (s_pickerFocus) { ImGui::SetKeyboardFocusHere(); s_pickerFocus = false; }
		ImGui::InputTextWithHint("##q", "Search", &s_pickerQuery);

		ImGui::BeginChild("##list", ImVec2(280.0f, 220.0f), false);
		if (target != HE::UUID{} &&
		    ImGui::Selectable("(none)", false))
		{
			if (undo && ctx.undoSys) ctx.undoSys->snapshotNow("Clear Asset");
			target = HE::UUID{};
			action = SlotAction::Cleared;
			ImGui::CloseCurrentPopup();
		}
		int shownCount = 0;
		if (s_pickerOwner == (idSuffix ? idSuffix : ""))
		{
			if (!s_pickerShownValid || s_pickerShownQuery != s_pickerQuery)
			{
				s_pickerShown.clear();
				for (int i = 0; i < static_cast<int>(s_pickerItems.size()); ++i)
					if (HcEditorUtil::assetMatchesQuery(s_pickerItems[static_cast<std::size_t>(i)].label,
					                                    s_pickerItems[static_cast<std::size_t>(i)].path,
					                                    s_pickerQuery))
						s_pickerShown.push_back(i);
				s_pickerShownQuery = s_pickerQuery;
				s_pickerShownValid = true;
			}
			shownCount = static_cast<int>(s_pickerShown.size());
			// Only the rows in the list's window are submitted; every row is one
			// line of text, so the clipper's measured height holds for all.
			ImGuiListClipper clipper;
			clipper.Begin(shownCount);
			while (clipper.Step())
				for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
				{
					const int index = s_pickerShown[static_cast<std::size_t>(row)];
					const auto& a = s_pickerItems[static_cast<std::size_t>(index)];
					// The id is the item's index, not label + path: no string per row,
					// and the list is fixed while the popup is open.
					ImGui::PushID(index);
					if (ImGui::Selectable(a.label.c_str()) && ctx.contentManager)
					{
						const HE::UUID id = ctx.contentManager->loadAsset(a.path);
						// Type-checked exactly like a drop: the scan sniffs headers,
						// and a header that lied would otherwise put a wrong-typed
						// UUID into the slot.
						if (id != HE::UUID{} && resolveAsset(*ctx.contentManager, id, want, nullptr))
						{
							if (undo && ctx.undoSys) ctx.undoSys->snapshotNow("Assign Asset");
							target = id;
							action = SlotAction::Assigned;
						}
						else
							HE_LOG_WARN(Editor, "Editor: could not load asset '%s'", a.path.c_str());
						ImGui::CloseCurrentPopup();
					}
					// The list shows the file stem, so the path is what the hover is
					// for — two assets called "Idle" are told apart by nothing else.
					if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", a.path.c_str());
					ImGui::PopID();
				}
		}
		if (shownCount == 0)
			ImGui::TextDisabled(s_pickerItems.empty() ? "(no assets of this type in the project)"
			                                          : "(nothing matches)");
		ImGui::EndChild();
		ImGui::EndPopup();
	}

	if (showClear && target != HE::UUID{})
	{
		ImGui::SameLine();
		if (ImGui::SmallButton((std::string("Clear##") + idSuffix).c_str()))
		{
			if (undo && ctx.undoSys) ctx.undoSys->snapshotNow("Clear Asset");
			target = HE::UUID{};
			action = SlotAction::Cleared;
		}
	}
	return action;
}

// ── Dialog placement (see the header for why this exists) ────────────────────
void pinDialogToEditorWindow(ImVec2 minSize, float margin)
{
	const ImGuiViewport* vp = ImGui::GetMainViewport();

	// Never let a dialog grow past the editor window: the moment its rectangle
	// protrudes, ImGui gives it its own OS window and it can be buried behind us.
	// Constraints are applied after SetNextWindowSize and after auto-resize, so
	// this caps whatever the caller (or the content) asked for.
	const ImVec2 maxSize(std::max(240.0f, vp->WorkSize.x - margin * 2.0f),
	                     std::max(180.0f, vp->WorkSize.y - margin * 2.0f));

	// Min of 0 = "keep whatever you would have picked". The cap wins over the
	// caller's minimum: a dialog wider than the editor is the bug being fixed.
	ImGui::SetNextWindowSizeConstraints(
		ImVec2(std::min(minSize.x, maxSize.x), std::min(minSize.y, maxSize.y)), maxSize);
	ImGui::SetNextWindowPos(vp->GetWorkCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
}

void clampCurrentWindowToEditorWindow(float margin)
{
	const ImGuiViewport* vp   = ImGui::GetMainViewport();
	const ImVec2         pos  = ImGui::GetWindowPos();
	const ImVec2         size = ImGui::GetWindowSize();

	// max() guards the case where the panel is larger than the editor window: the
	// top-left corner then wins, so the title bar (and its close button) stays
	// reachable instead of the window being pushed off to the left.
	const float minX = vp->WorkPos.x + margin;
	const float minY = vp->WorkPos.y + margin;
	const float maxX = vp->WorkPos.x + std::max(margin, vp->WorkSize.x - size.x - margin);
	const float maxY = vp->WorkPos.y + std::max(margin, vp->WorkSize.y - size.y - margin);

	const ImVec2 want(std::clamp(pos.x, minX, maxX), std::clamp(pos.y, minY, maxY));
	if (want.x != pos.x || want.y != pos.y)
		ImGui::SetWindowPos(want);
}

void raiseDetachedModals(SDL_Window* mainWindow)
{
	if (!mainWindow) return;

	// Only act on the transition into focus. Raising every frame would fight the
	// user for the focus they may be trying to give another window of ours.
	static bool s_hadFocus = true;
	const bool  hasFocus   = (SDL_GetWindowFlags(mainWindow) & SDL_WINDOW_INPUT_FOCUS) != 0;
	const bool  cameForward = hasFocus && !s_hadFocus;
	s_hadFocus = hasFocus;
	if (!cameForward) return;

	ImGuiContext* g = ImGui::GetCurrentContext();
	if (!g) return;
	const ImGuiViewport* mainVp = ImGui::GetMainViewport();

	for (const ImGuiPopupData& popup : g->OpenPopupStack)
	{
		const ImGuiWindow* w = popup.Window;
		if (!w || !w->Active || (w->Flags & ImGuiWindowFlags_Modal) == 0) continue;
		const ImGuiViewport* vp = w->Viewport;
		if (!vp || vp == mainVp || vp->PlatformHandle == nullptr) continue;
		const SDL_WindowID id = static_cast<SDL_WindowID>(
			reinterpret_cast<intptr_t>(vp->PlatformHandle));
		if (SDL_Window* win = SDL_GetWindowFromID(id))
			SDL_RaiseWindow(win);
	}
}

ImGuiMouseCursor mouseCursorForUI(int uiCursor)
{
	switch (static_cast<HE::UICursor>(uiCursor))
	{
		case HE::UICursor::Hand:       return ImGuiMouseCursor_Hand;
		case HE::UICursor::Text:       return ImGuiMouseCursor_TextInput;
		case HE::UICursor::ResizeWE:   return ImGuiMouseCursor_ResizeEW;
		case HE::UICursor::ResizeNS:   return ImGuiMouseCursor_ResizeNS;
		case HE::UICursor::ResizeNWSE: return ImGuiMouseCursor_ResizeNWSE;
		case HE::UICursor::ResizeNESW: return ImGuiMouseCursor_ResizeNESW;
		case HE::UICursor::Move:       return ImGuiMouseCursor_ResizeAll;
		case HE::UICursor::No:         return ImGuiMouseCursor_NotAllowed;
		case HE::UICursor::Wait:       return ImGuiMouseCursor_Wait;
		case HE::UICursor::Crosshair:  return ImGuiMouseCursor_None;
		default:                       return ImGuiMouseCursor_Arrow;
	}
}

void setMouseCursorForUI(int uiCursor)
{
	ImGui::SetMouseCursor(mouseCursorForUI(uiCursor));
	if (static_cast<HE::UICursor>(uiCursor) != HE::UICursor::Crosshair) return;
	// The cross itself: white on a dark edge, so it reads on any picture.
	const ImVec2 p = ImGui::GetIO().MousePos;
	const float  r = 9.0f;
	ImDrawList* dl = ImGui::GetForegroundDrawList();
	for (int pass = 0; pass < 2; ++pass)
	{
		const ImU32 col = pass == 0 ? IM_COL32(0, 0, 0, 200) : IM_COL32(255, 255, 255, 255);
		const float th  = pass == 0 ? 3.0f : 1.0f;
		dl->AddLine(ImVec2(p.x - r, p.y), ImVec2(p.x + r + 1.0f, p.y), col, th);
		dl->AddLine(ImVec2(p.x, p.y - r), ImVec2(p.x, p.y + r + 1.0f), col, th);
	}
}

void drawEye(ImDrawList* dl, const ImVec2& min, float size, ImU32 col, bool open)
{
	const ImVec2 c(min.x + size * 0.5f, min.y + size * 0.5f);
	const float  rx = size * 0.44f, ry = size * 0.27f;
	const float  th = std::max(1.0f, size * 0.09f);
	dl->AddEllipse(c, ImVec2(rx, ry), col, 0.0f, 0, th);
	if (open)
		dl->AddCircleFilled(c, size * 0.14f, col);
	else
		// Shut: a slash through it, corner to corner, the universal "not".
		dl->AddLine(ImVec2(c.x - rx, c.y + ry), ImVec2(c.x + rx, c.y - ry), col, th);
}

void drawPadlock(ImDrawList* dl, const ImVec2& min, float size, ImU32 col, bool locked)
{
	const float th = std::max(1.0f, size * 0.09f);
	const float w  = size * 0.56f;                 // body width
	const float x0 = min.x + (size - w) * 0.5f, x1 = x0 + w;
	const float y1 = min.y + size * 0.92f;         // body bottom
	const float y0 = min.y + size * 0.50f;         // body top
	dl->AddRectFilled(ImVec2(x0, y0), ImVec2(x1, y1), col, size * 0.08f);
	// The shackle: an arc over the body when locked; when open it stands
	// beside it, one leg lifted, so the two states read apart at a glance.
	const float r  = w * 0.32f;
	const float cx = locked ? (x0 + x1) * 0.5f : x1 - r * 0.15f;
	const float cy = y0 - r * 0.15f;
	dl->PathClear();
	dl->PathArcTo(ImVec2(cx, cy), r, IM_PI, IM_PI * 2.0f, 12);
	if (locked)
	{
		dl->PathLineTo(ImVec2(cx + r, y0));
		dl->PathStroke(col, ImDrawFlags_None, th);
		dl->PathLineTo(ImVec2(cx - r, cy));
		dl->PathLineTo(ImVec2(cx - r, y0));
		dl->PathStroke(col, ImDrawFlags_None, th);
	}
	else
	{
		dl->PathLineTo(ImVec2(cx + r, cy + r * 0.4f));
		dl->PathStroke(col, ImDrawFlags_None, th);
		dl->PathLineTo(ImVec2(cx - r, cy));
		dl->PathLineTo(ImVec2(cx - r, y0));
		dl->PathStroke(col, ImDrawFlags_None, th);
	}
}

} // namespace EditorWidgets
