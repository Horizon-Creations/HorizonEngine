#pragma once
#include <imgui.h>
#include <string>
#include <vector>
#include "AssetAutosave.h"

struct AppContext;

// ── The Camera Shake editor ──────────────────────────────────────────────────
// A tab editor for a Camera Shake asset: the authored fields of one
// HE::ShakeInstance (amplitudes, frequency, duration, blends, seed), which
// Engine::Rendering::Camera::playShake(asset) plays. Same shape as BoneMaskPanel.
namespace CameraShakePanel
{
	void render(AppContext& ctx, const std::string& assetPath,
	            const ImVec2& pos, const ImVec2& size);

	// Header sniff (cached) for the double-click / tab dispatch chains.
	bool isCameraShakeAsset(const std::string& path);

	bool isDirty(const std::string& path);
	bool reloadFromDisk(const std::string& assetPath);
	void appendDirtyPaths(std::vector<std::string>& out);
	// Crash-recovery copies of the unsaved tabs (EditorUI::appendAssetSnapshots).
	void appendSnapshots(AppContext& ctx, std::vector<HE::Ed::AssetSnapshotSource>& out);
	bool save(AppContext& ctx, const std::string& path);
	void forget(const std::string& path);
}
