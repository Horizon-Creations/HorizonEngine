#pragma once
#include <imgui.h>
#include <string>
#include <vector>
#include "AssetAutosave.h"

struct AppContext;

// ── The String Table editor ──────────────────────────────────────────────────
// A tab for a String Table asset: a row per key, a column per language, what is
// not translated yet marked. Saving writes the asset AND the .csv it was imported
// from (HE::loc::tableToCsv), so the next import brings back the same table. Same
// shape as CameraShakePanel.
namespace StringTablePanel
{
	void render(AppContext& ctx, const std::string& assetPath,
	            const ImVec2& pos, const ImVec2& size);

	// Header sniff (cached) for the double-click / tab dispatch chains.
	bool isStringTableAsset(const std::string& path);

	bool isDirty(const std::string& path);
	bool reloadFromDisk(const std::string& assetPath);
	void appendDirtyPaths(std::vector<std::string>& out);
	// Crash-recovery copies of the unsaved tabs (EditorUI::appendAssetSnapshots).
	void appendSnapshots(AppContext& ctx, std::vector<HE::Ed::AssetSnapshotSource>& out);
	bool save(AppContext& ctx, const std::string& path);
	void forget(const std::string& path);

	// The editor's font has no Chinese, Arabic or Thai: the system fonts an open
	// table's texts need, added to it. Called BEFORE ImGui::NewFrame, a font in use
	// must not change under the frame that draws with it.
	void addWantedFonts();
}
