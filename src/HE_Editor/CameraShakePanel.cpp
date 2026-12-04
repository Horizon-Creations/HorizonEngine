#include "CameraShakePanel.h"
#include <Platform/ProjectWriteGate.h>
#include "NotificationStore.h"      // a save that fails has to say so
#include "EditorApplication.h"     // AppContext
#include "EditorAssetTypeCache.h"  // shared, invalidatable path → AssetType sniff
#include "EditorPanelState.h"      // shared per-tab state map
#include "EditorToolbar.h"         // shared toolbar strip
#include "EditorHelp.h"            // Help::Scope — "Camera Shake Editor/<label>"
#include "EditorWidgets.h"

#include <HorizonScene/CameraShake.h>
#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <Types/Enums.h>

#include <imgui.h>

#include <algorithm>
#include <string>
#include <vector>

namespace
{

struct PanelState
{
	bool              loaded = false;
	bool              dirty  = false;
	std::string       relPath;
	HE::UUID          assetId;
	HE::ShakeInstance shake;
};
AssetPanelState<PanelState> s_states;

bool saveState(PanelState& st, AppContext& ctx)
{
	if (!ctx.contentManager) return false;
	CameraShakeAsset* a = ctx.contentManager->getCameraShakeMutable(st.assetId);
	if (!a)
	{
		HE::Ed::notify(HE::Ed::NoteLevel::Important, "Not saved", "This camera shake asset is no longer loaded.");
		return false;
	}
	a->json = HE::shakeToJson(st.shake);
	if (!ctx.contentManager->saveAsset(*a))
	{
		if (!HE::ProjectWriteGate::locked())
			HE::Ed::notify(HE::Ed::NoteLevel::Important, "Not saved", "The file could not be written.");
		return false;
	}
	st.dirty = false;
	return true;
}

} // namespace

bool CameraShakePanel::isCameraShakeAsset(const std::string& path)
{ return EditorAssetTypeCache::is(path, HE::AssetType::CameraShake); }

bool CameraShakePanel::isDirty(const std::string& path) { return s_states.dirty(path); }

bool CameraShakePanel::reloadFromDisk(const std::string& assetPath)
{
	auto* st = s_states.find(assetPath);
	if (!st) return false;
	st->loaded = false;
	st->dirty  = false;
	return true;
}

void CameraShakePanel::appendDirtyPaths(std::vector<std::string>& out)
{ s_states.appendDirtyPaths(out); }

void CameraShakePanel::appendSnapshots(AppContext& ctx, std::vector<HE::Ed::AssetSnapshotSource>& out)
{
	ContentManager* cm = ctx.contentManager;
	if (!cm) return;
	s_states.forEach([&](const std::string&, PanelState& st) {
		if (!st.dirty || st.relPath.empty()) return;
		out.push_back({ cm->resolveSavePath(st.relPath), [cm, assetId = st.assetId, shake = st.shake](const std::string& dest) {
			const CameraShakeAsset* a = cm->getCameraShake(assetId);
			if (!a) return false;
			CameraShakeAsset copy = *a;
			copy.json = HE::shakeToJson(shake);
			return cm->writeAssetTo(copy, dest);
		} });
	});
}

bool CameraShakePanel::save(AppContext& ctx, const std::string& path)
{
	PanelState* st = s_states.find(path);
	if (!st || !st->dirty) return true;   // "not mine" reads as success
	return saveState(*st, ctx);
}

void CameraShakePanel::forget(const std::string& path) { s_states.forget(path); }

void CameraShakePanel::render(AppContext& ctx, const std::string& assetPath,
                              const ImVec2& pos, const ImVec2& size)
{
	PanelState& st = s_states[assetPath];
	if (!st.loaded && ctx.contentManager)
	{
		st.relPath = ctx.contentManager->toContentRelativePath(assetPath);
		st.assetId = ctx.contentManager->loadAsset(st.relPath);
		st.shake   = HE::ShakeInstance{};
		if (const CameraShakeAsset* a = ctx.contentManager->getCameraShake(st.assetId))
			HE::shakeFromJson(a->json, st.shake);   // empty (a stub) keeps the defaults
		st.loaded = true;
	}

	HE::Ed::Help::Scope helpScope("Camera Shake Editor");
	ImGui::SetNextWindowPos(pos);
	ImGui::SetNextWindowSize(size);
	ImGui::Begin(("##camerashake_" + assetPath).c_str(), nullptr,
		ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
		ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
		ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoSavedSettings);

	{
		namespace T = EditorToolbar;
		T::Bar bar;
		T::assetHeader(bar, assetPath, st.dirty);
		bar.group();
		bar.readout(nullptr, "Camera Shake", T::kFgDim);
		bar.endGroup();
		if (T::saveButton(bar, true)) saveState(st, ctx);
	}

	{
		EditorWidgets::WrapText wrap;
		ImGui::TextDisabled("A shake a script or graph plays with Play Camera Shake Asset. It moves");
		ImGui::TextDisabled("and turns the camera by noise, never a sine, so the same shake looks");
		ImGui::TextDisabled("the same every time it plays.");
	}
	ImGui::Spacing();

	namespace Row = EditorWidgets::Row;
	HE::ShakeInstance& s = st.shake;
	bool changed = false;
	changed |= Row::dragFloat3("Position", &s.posAmplitude.x, 0.005f, 0.0f, 10.0f, "%.3f m");
	changed |= Row::dragFloat3("Rotation", &s.rotAmplitude.x, 0.05f, 0.0f, 90.0f, "%.2f deg");
	changed |= Row::dragFloat("Frequency", &s.frequency, 0.1f, 0.0f, 120.0f, "%.1f Hz");
	changed |= Row::dragFloat("Duration", &s.duration, 0.01f, 0.0f, 60.0f, "%.2f s");
	changed |= Row::dragFloat("Blend In", &s.blendIn, 0.01f, 0.0f, 10.0f, "%.2f s");
	changed |= Row::dragFloat("Blend Out", &s.blendOut, 0.01f, 0.0f, 10.0f, "%.2f s");
	int seed = static_cast<int>(s.seed);
	if (Row::inputInt("Seed", &seed))
	{
		s.seed = static_cast<uint32_t>(std::max(0, seed));
		changed = true;
	}
	if (changed) st.dirty = true;

	{
		EditorWidgets::WrapText wrap;
		ImGui::Spacing();
		ImGui::TextDisabled(s.duration <= 0.0f
			? "Duration 0 runs until the script stops the shake it got back."
			: "Seed 0 picks a fresh one each time the shake plays.");
	}

	ImGui::End();
}
