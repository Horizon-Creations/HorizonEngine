#pragma once
#include "CollabDocSync.h"
#include "EditorUI.h"
#include <imgui.h>
#include <string>
#include <vector>
#include "AssetAutosave.h"

namespace HE { struct UIWidgetTree; class UIElement; struct UIWidgetRect; }

// The UI Widget editor (UMG-style) — a top-level editor tab opened by
// double-clicking a UI Widget asset in the Content Browser. Edits the
// HE::UIWidgetTree stored in the UIWidgetAsset (treeJson = source of truth):
// a palette of element types, a WYSIWYG canvas with drag&drop placement,
// resize handles and parent-relative anchoring, a hierarchy panel, and a
// details panel that assigns per-element materials and behavior scripts.
//
// Panel state is keyed by asset path (survives tab switches / close+reopen),
// mirroring MaterialEditorPanel.
namespace UIEditorPanel
{
	// Render the editor for the widget at `assetPath`, filling the given rect.
	void render(AppContext& ctx, const std::string& assetPath,
	            const ImVec2& pos, const ImVec2& size);

	// True if the tree has edits not yet saved to disk (drives the tab's dirty mark).
	bool isDirty(const std::string& assetPath);

	// Re-read the file on the next frame (collab: a peer's change landed).
	bool reloadFromDisk(const std::string& assetPath);
	// Paths of every unsaved tab this panel holds, open or already closed.
	// See AssetPanelState::appendDirtyPaths — a closed dirty tab keeps its
	// state but leaves the tab vector, so the quit guard must ask here.
	void appendDirtyPaths(std::vector<std::string>& out);
	// Crash-recovery copies of the unsaved widgets (EditorUI::appendAssetSnapshots).
	void appendSnapshots(AppContext& ctx, std::vector<HE::Ed::AssetSnapshotSource>& out);

	// Write this tab's tree + graph to disk, exactly like the header's Save button —
	// so the close/quit prompt can save this asset without the user having to walk
	// back into the tab. Returns true when nothing is left unsaved for this path
	// (including the "this panel never held it" case).
	bool save(AppContext& ctx, const std::string& assetPath);

	// Whether the .hasset at `path` is a UI widget asset (header sniff; cached).
	bool isWidgetAsset(const std::string& path);

	// Drop cached editor state for `path`.
	void forget(const std::string& assetPath);

	// Drop every live Try instance (the next frame builds a fresh one). Before the
	// project's C++ library is swapped or unloaded: a native widget class runs in it.
	void dropTryRuns();

	// The live documents behind this tab, for collaboration's item-level sync.
	// Empty when this panel does not hold `assetPath` — same "ask everyone, the
	// owner answers" dispatch as save() and reloadFromDisk().
	CollabDocSync::DocBindings collabDocs(const std::string& assetPath);

	// ── Authoring a widget from outside the editor (McpToolRegistry.h) ───────
	// The same tree collabDocs wraps, handed out raw so the MCP widget tools can
	// edit it. Null unless this panel already HOLDS the asset, and that is the
	// point: while a tab has it, the tab's tree is the truth and the loaded
	// asset is only a copy the tab refreshes — an MCP edit written into that
	// copy would be thrown away by the human's next Save.
	//
	// These four take the CONTENT-RELATIVE path, not the absolute one the
	// functions above are keyed by: that is the address every MCP tool uses, and
	// a full filesystem path on that interface would put the user's home
	// directory into a conversation for no gain.
	HE::UIWidgetTree* liveTree(const std::string& contentPath);
	// Finish an edit of that tree: the undo snapshot, the dirty mark and the
	// refresh of the loaded asset — commitEdit, which is what the panel itself
	// calls after a human's edit, so the two leave the tab in the same state.
	void markEdited(AppContext& ctx, const std::string& contentPath);
	// isDirty()/save(), addressed the same way.
	bool isDirtyByContentPath(const std::string& contentPath);
	bool saveByContentPath(AppContext& ctx, const std::string& contentPath);

	// Test hooks for the hierarchy column's row clipping. Off draws every row,
	// the reference a clipped frame is compared against; the count is how many
	// rows the last frame submitted.
	void setHierarchyRowClipping(bool on);
	// The toolbar's State for an open designer (0 = Normal, 1 = Hovered,
	// 2 = Pressed, 3 = Focused, 4 = Disabled) — what a click in its popup sets.
	void setPreviewState(const std::string& assetPath, int state);
	// The toolbar's Focus view for an open designer — what a click on it sets.
	void setFocusPaths(const std::string& assetPath, bool on);
	// The eye and the padlock of a hierarchy row, and the hierarchy's search
	// box, for an open designer — what a click on each / typing sets. View
	// state: none of it is saved with the widget.
	void setDesignHidden(const std::string& assetPath, int elementId, bool hidden);
	void setDesignLocked(const std::string& assetPath, int elementId, bool locked);
	void setHierarchyFilter(const std::string& assetPath, const std::string& text);
	// The toolbar's Try for an open designer — what a click on it sets — and
	// the tree of the live instance it runs (null while Try is off).
	void setTryMode(const std::string& assetPath, bool on);
	const HE::UIWidgetTree* tryTree(const std::string& assetPath);
	// Details → Canvas → Preview size, by its row (0 = Authored size, 3 = 2560 x 1080).
	// Takes effect while nothing is selected, as the combo itself does.
	void setPreviewSize(const std::string& assetPath, int index);
	// Embed a widget at the root of an open designer's page, as dropping it
	// from the content browser onto the hierarchy does. The new element's id.
	int  addWidgetRef(AppContext& ctx, const std::string& assetPath, const std::string& widgetPath);
	// What one pixel of a drag on a Details number field changes, and the
	// bounds the value is held in (lo >= hi = none).
	float dragSpeedFor(const HE::UIElement& e, const std::string& prop, float& lo, float& hi);
	// A widget (content path) the designer wants opened in a tab of its own: a
	// double click on an embedded widget, or its "Open Widget". Empty = none;
	// taking it clears it. The editor's tab bar asks once a frame.
	std::string takeOpenRequest();
	// Try's second line: what the pointer is on and what has the focus.
	std::string tryStatus(const std::string& assetPath);
	// What the canvas shows while an element is dragged: how far `in` is from
	// the left, top, right and bottom of `frame`.
	void distancesToFrame(const HE::UIWidgetRect& in, const HE::UIWidgetRect& frame, float d[4]);
	// The canvas zoom of an open designer, and the per-document memory of it
	// (zoom, pan, preview size, snapping) that survives closing the tab. The
	// memory lives in the editor's config; a test without one asks for it in
	// memory, which also empties it.
	float canvasZoom(const std::string& assetPath);
	void  setCanvasZoom(const std::string& assetPath, float zoom);
	void  keepViewsInMemory(bool on);
	// The palette's "List" switch: components as rows instead of tiles.
	void  setPaletteList(bool on);
	// The primary selection of an open designer (0 = none).
	int  selectedElement(const std::string& assetPath);
	int  hierarchyRowsDrawn();

}
