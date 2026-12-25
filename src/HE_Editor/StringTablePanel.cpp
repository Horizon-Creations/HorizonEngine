#include "StringTablePanel.h"
#include <Platform/ProjectWriteGate.h>
#include "NotificationStore.h"      // a save that fails has to say so
#include "EditorApplication.h"     // AppContext
#include "EditorAssetTypeCache.h"  // shared, invalidatable path → AssetType sniff
#include "EditorPanelState.h"      // shared per-tab state map
#include "EditorToolbar.h"         // shared toolbar strip
#include "EditorHelp.h"            // Help::Scope — "String Table Editor/<label>"
#include "EditorWidgets.h"
#include "ImporterCommon.h"        // Importer::sourceFileOf

#include <ContentManager/ContentManager.h>
#include <ContentManager/Assets.h>
#include <Localization/Localization.h>
#include <Renderer/UIFont.h>
#include <Types/Enums.h>

#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <set>
#include <string>
#include <vector>

namespace
{

struct PanelState
{
	bool           loaded = false;
	bool           dirty  = false;
	std::string    relPath;
	std::string    source;     // the .csv it was imported from; "" = made in the editor
	HE::UUID       assetId;
	HE::loc::Table table;
	HE::loc::Table asLoaded;   // what `table` was, for a source somebody else changed
	std::string    filter, newKey, newLanguage;
	bool           onlyMissing = false;
	std::string    scrollTo;   // a key just added
};
AssetPanelState<PanelState> s_states;

std::set<std::string> s_fontsWanted, s_fontsAdded;   // files

// Which system fonts the editor needs to show `table`: one look per text at its first character nobody has.
void wantFonts(const HE::loc::Table& table)
{
	ImFont* font = ImGui::GetIO().FontDefault ? ImGui::GetIO().FontDefault : ImGui::GetFont();
	std::set<uint32_t> blocks;
	for (const auto& [key, texts] : table.rows)
		for (size_t l = 0; l < texts.size(); ++l)
			for (size_t i = 0; i < texts[l].size(); )
			{
				const uint32_t cp = HE::uiUtf8Decode(texts[l], i);
				if (cp < 0x0370 || cp > 0xFFFF || !blocks.insert(cp >> 8).second) continue;
				if (font->IsGlyphInFont(static_cast<ImWchar>(cp))) continue;
				if (const std::string file = HE::uiSystemFontFile(cp, table.languages[l]); !file.empty() && !s_fontsAdded.count(file))
					s_fontsWanted.insert(file);
			}
}

std::string readFile(const std::string& path)
{
	std::ifstream in(std::filesystem::u8path(path), std::ios::binary);
	return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

bool saveState(PanelState& st, AppContext& ctx)
{
	namespace fs = std::filesystem;
	if (!ctx.contentManager) return false;
	StringTableAsset* a = ctx.contentManager->getStringTableMutable(st.assetId);
	if (!a)
	{
		HE::Ed::notify(HE::Ed::NoteLevel::Important, "Not saved", "This string table is no longer loaded.");
		return false;
	}
	// The file first in thought, last in deed: what somebody else wrote into it since goes into the table too.
	std::error_code ec;
	const bool hasSource = !st.source.empty() && fs::is_regular_file(fs::u8path(st.source), ec);
	const std::string existing = hasSource ? readFile(st.source) : std::string();
	if (hasSource)
	{
		std::string why;
		const auto theirs = HE::loc::tableFromCsv(existing, &why);
		if (!theirs)
		{
			HE::Ed::notify(HE::Ed::NoteLevel::Important, "Not saved", st.source + " cannot be read as a table: " + why);
			return false;
		}
		st.table = HE::loc::mergeTables(st.asLoaded, st.table, *theirs);
	}
	a->json = HE::loc::tableToJson(st.table);
	if (!ctx.contentManager->saveAsset(*a))
	{
		if (!HE::ProjectWriteGate::locked())
			HE::Ed::notify(HE::Ed::NoteLevel::Important, "Not saved", "The file could not be written.");
		return false;
	}
	if (hasSource)
	{
		// Written beside it and moved over: a full disk must not cost the translators their table.
		const fs::path target = fs::u8path(st.source), part = fs::u8path(st.source + ".part");
		const std::string csv = HE::loc::tableToCsv(st.table, existing);
		{ std::ofstream out(part, std::ios::binary); out << csv; out.flush(); if (!out) ec = std::make_error_code(std::errc::io_error); }
		if (!ec) fs::rename(part, target, ec);
		if (ec)
		{
			std::error_code ignored;
			fs::remove(part, ignored);
			HE::Ed::notify(HE::Ed::NoteLevel::Important, "The .csv was not written",
			               "The asset is saved, but " + st.source + " could not be written (open in a spreadsheet?). "
			               "Importing it again would undo these changes: close it there and save once more.");
			return false;   // stays marked as unsaved
		}
	}
	st.asLoaded = st.table;
	st.dirty    = false;
	HE::loc::refreshFromContent(*ctx.contentManager);   // the viewport shows it at once
	return true;
}

bool contains(const std::string& text, const std::string& lowerNeedle)
{
	std::string t = text;
	std::transform(t.begin(), t.end(), t.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return t.find(lowerNeedle) != std::string::npos;
}

} // namespace

bool StringTablePanel::isStringTableAsset(const std::string& path)
{ return EditorAssetTypeCache::is(path, HE::AssetType::StringTable); }

bool StringTablePanel::isDirty(const std::string& path) { return s_states.dirty(path); }

bool StringTablePanel::reloadFromDisk(const std::string& assetPath)
{
	auto* st = s_states.find(assetPath);
	if (!st) return false;
	st->loaded = false;
	st->dirty  = false;
	return true;
}

void StringTablePanel::appendDirtyPaths(std::vector<std::string>& out)
{ s_states.appendDirtyPaths(out); }

void StringTablePanel::appendSnapshots(AppContext& ctx, std::vector<HE::Ed::AssetSnapshotSource>& out)
{
	ContentManager* cm = ctx.contentManager;
	if (!cm) return;
	s_states.forEach([&](const std::string&, PanelState& st) {
		if (!st.dirty || st.relPath.empty()) return;
		out.push_back({ cm->resolveSavePath(st.relPath), [cm, assetId = st.assetId, table = st.table](const std::string& dest) {
			const StringTableAsset* a = cm->getStringTable(assetId);
			if (!a) return false;
			StringTableAsset copy = *a;
			copy.json = HE::loc::tableToJson(table);
			return cm->writeAssetTo(copy, dest);
		} });
	});
}

bool StringTablePanel::save(AppContext& ctx, const std::string& path)
{
	PanelState* st = s_states.find(path);
	if (!st || !st->dirty) return true;   // "not mine" reads as success
	return saveState(*st, ctx);
}

void StringTablePanel::forget(const std::string& path) { s_states.forget(path); }

void StringTablePanel::addWantedFonts()
{
	ImGuiIO& io = ImGui::GetIO();
	if (s_fontsWanted.empty() || !io.FontDefault) return;
	for (const std::string& file : s_fontsWanted)
	{
		s_fontsAdded.insert(file);
		ImFontConfig cfg;
		cfg.MergeMode = true;
		cfg.DstFont   = io.FontDefault;
		io.Fonts->AddFontFromFileTTF(file.c_str(), 0.0f, &cfg);
	}
	s_fontsWanted.clear();
}

void StringTablePanel::render(AppContext& ctx, const std::string& assetPath,
                              const ImVec2& pos, const ImVec2& size)
{
	PanelState& st = s_states[assetPath];
	if (!st.loaded && ctx.contentManager)
	{
		st.relPath = ctx.contentManager->toContentRelativePath(assetPath);
		st.assetId = ctx.contentManager->loadAsset(st.relPath);
		st.source  = Importer::sourceFileOf(assetPath);
		st.table   = HE::loc::Table{};
		if (const StringTableAsset* a = ctx.contentManager->getStringTable(st.assetId))
			if (auto t = HE::loc::tableFromJson(a->json)) st.table = std::move(*t);
		if (st.table.languages.empty()) st.table.languages = { "en" };   // a new one
		st.asLoaded = st.table;
		wantFonts(st.table);
		st.loaded = true;
	}
	HE::loc::Table& table = st.table;

	HE::Ed::Help::Scope helpScope("String Table Editor");
	ImGui::SetNextWindowPos(pos);
	ImGui::SetNextWindowSize(size);
	ImGui::Begin(("##stringtable_" + assetPath).c_str(), nullptr,
		ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
		ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
		ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoSavedSettings);

	int missing = 0;
	for (const auto& [key, texts] : table.rows)
		for (const std::string& s : texts) missing += s.empty();
	{
		namespace T = EditorToolbar;
		T::Bar bar;
		T::assetHeader(bar, assetPath, st.dirty);
		bar.group();
		bar.readout(nullptr, (std::to_string(table.rows.size()) + " texts, " + (missing ? std::to_string(missing) + " missing" : std::string("all translated"))).c_str(),
		            T::kFgDim);
		bar.endGroup();
		if (T::saveButton(bar, true)) saveState(st, ctx);
	}

	// ── What to see ──────────────────────────────────────────────────────────
	const float fieldW = ImGui::GetFontSize() * 13.0f;
	ImGui::SetNextItemWidth(fieldW);
	ImGui::InputTextWithHint("##find", "Find in keys and texts", &st.filter);
	EditorWidgets::helpForKey("String Table Editor/Find");
	ImGui::SameLine();
	EditorWidgets::checkbox("Only missing", &st.onlyMissing);
	ImGui::SameLine(0.0f, ImGui::GetFontSize() * 1.5f);
	// The language the editor itself shows "loc:" texts in, over every table of the project.
	ImGui::SetNextItemWidth(fieldW);
	const std::string running = HE::loc::language();
	if (ImGui::BeginCombo("##preview", running.empty() ? "Preview language" : ("Preview: " + HE::loc::nativeName(running)).c_str()))
	{
		for (const std::string& l : HE::loc::languages())
			if (ImGui::Selectable((HE::loc::nativeName(l) + " (" + l + ")").c_str(), l == running)) HE::loc::chooseLanguage({ l });
		ImGui::EndCombo();
	}
	EditorWidgets::helpForKey("String Table Editor/Preview language");

	// ── What to add ──────────────────────────────────────────────────────────
	const auto hasKey = [&](const std::string& k)
	{ return std::any_of(table.rows.begin(), table.rows.end(), [&](const auto& r) { return r.first == k; }); };
	ImGui::SetNextItemWidth(fieldW);
	const bool enterKey = ImGui::InputTextWithHint("##newkey", "New key, e.g. menu.start", &st.newKey, ImGuiInputTextFlags_EnterReturnsTrue);
	EditorWidgets::helpForKey("String Table Editor/Add key");
	ImGui::SameLine();
	ImGui::BeginDisabled(st.newKey.empty() || hasKey(st.newKey));
	if ((EditorWidgets::button("Add key") || enterKey) && !st.newKey.empty() && !hasKey(st.newKey))
	{
		table.rows.emplace_back(st.newKey, std::vector<std::string>(table.languages.size()));
		st.scrollTo = st.newKey;
		st.newKey.clear();
		st.filter.clear();
		st.dirty = true;
	}
	ImGui::EndDisabled();
	EditorWidgets::helpForLabel("Add key");
	ImGui::SameLine(0.0f, ImGui::GetFontSize() * 1.5f);
	ImGui::SetNextItemWidth(fieldW);
	const bool enterLanguage = ImGui::InputTextWithHint("##newlanguage", "New language, e.g. fr, pt-BR", &st.newLanguage, ImGuiInputTextFlags_EnterReturnsTrue);
	EditorWidgets::helpForKey("String Table Editor/Add language");
	ImGui::SameLine();
	const std::string language = HE::loc::languageOfName("t." + st.newLanguage);   // "" for what is no language
	const bool canAdd = !language.empty() && std::find(table.languages.begin(), table.languages.end(), language) == table.languages.end();
	ImGui::BeginDisabled(!canAdd);
	if ((EditorWidgets::button("Add language") || enterLanguage) && canAdd)
	{
		table.languages.push_back(language);
		for (auto& row : table.rows) row.second.emplace_back();
		st.newLanguage.clear();
		st.dirty = true;
	}
	ImGui::EndDisabled();
	EditorWidgets::helpForLabel("Add language");
	if (!st.newLanguage.empty()) { ImGui::SameLine(); ImGui::TextDisabled("%s", language.empty() ? "not a language code" : HE::loc::nativeName(language).c_str()); }
	ImGui::Spacing();

	// ── The table ────────────────────────────────────────────────────────────
	std::vector<int> shown;
	std::string needle = st.filter;
	std::transform(needle.begin(), needle.end(), needle.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	for (int r = 0; r < static_cast<int>(table.rows.size()); ++r)
	{
		const auto& [key, texts] = table.rows[static_cast<size_t>(r)];
		if (st.onlyMissing && std::none_of(texts.begin(), texts.end(), [](const std::string& s) { return s.empty(); })) continue;
		if (!needle.empty() && !contains(key, needle) && std::none_of(texts.begin(), texts.end(), [&](const std::string& s) { return contains(s, needle); })) continue;
		shown.push_back(r);
	}

	int removeRow = -1, removeLanguage = -1;
	const int columns = 2 + static_cast<int>(table.languages.size());
	const ImGuiTableFlags flags = ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable | ImGuiTableFlags_RowBg |
	                              ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_NoSavedSettings;
	if (columns <= 512 && ImGui::BeginTable("##texts", columns, flags, ImVec2(0.0f, ImGui::GetContentRegionAvail().y)))
	{
		const float free = ImGui::GetContentRegionAvail().x - ImGui::GetFontSize() * 11.0f - ImGui::GetFrameHeight() -
		                   ImGui::GetStyle().ScrollbarSize - static_cast<float>(columns) * (ImGui::GetStyle().CellPadding.x * 2.0f + 1.0f);
		const float textW = std::max(ImGui::GetFontSize() * 14.0f, free / static_cast<float>(table.languages.size()));
		ImGui::TableSetupScrollFreeze(1, 1);
		ImGui::TableSetupColumn("Key", 0, ImGui::GetFontSize() * 11.0f);
		for (const std::string& l : table.languages) ImGui::TableSetupColumn((HE::loc::nativeName(l) + " (" + l + ")##" + l).c_str(), 0, textW);
		ImGui::TableSetupColumn("##remove", ImGuiTableColumnFlags_NoResize, ImGui::GetFrameHeight());

		ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
		for (int c = 0; c < columns; ++c)
		{
			if (!ImGui::TableSetColumnIndex(c)) continue;
			ImGui::PushID(c);
			ImGui::TableHeader(ImGui::TableGetColumnName(c));
			if (c > 0 && c <= static_cast<int>(table.languages.size()) && ImGui::BeginPopupContextItem("##language"))
			{
				if (EditorWidgets::menuItem("Remove language", nullptr, false, table.languages.size() > 1)) removeLanguage = c - 1;
				ImGui::EndPopup();
			}
			ImGui::PopID();
		}

		ImGuiListClipper clip;
		clip.Begin(static_cast<int>(shown.size()), ImGui::GetFrameHeight() + ImGui::GetStyle().CellPadding.y * 2.0f);
		if (!st.scrollTo.empty())
			for (int i = 0; i < static_cast<int>(shown.size()); ++i)
				if (table.rows[static_cast<size_t>(shown[static_cast<size_t>(i)])].first == st.scrollTo) clip.IncludeItemByIndex(i);
		while (clip.Step())
			for (int i = clip.DisplayStart; i < clip.DisplayEnd; ++i)
			{
				const int r = shown[static_cast<size_t>(i)];
				auto& [key, texts] = table.rows[static_cast<size_t>(r)];
				ImGui::PushID(r);
				ImGui::TableNextRow();
				ImGui::TableSetColumnIndex(0);
				ImGui::AlignTextToFramePadding();
				ImGui::TextUnformatted(key.c_str());
				if (key == st.scrollTo) { ImGui::SetScrollHereY(0.5f); st.scrollTo.clear(); }
				for (size_t l = 0; l < texts.size(); ++l)
				{
					if (!ImGui::TableSetColumnIndex(static_cast<int>(l) + 1)) continue;
					ImGui::PushID(static_cast<int>(l));
					const bool empty = texts[l].empty();
					if (empty) ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.55f, 0.24f, 0.16f, 0.45f));
					ImGui::SetNextItemWidth(-1.0f);
					std::string cell = HE::loc::cellFromText(texts[l]);   // one line high: a break reads as \n
					if (ImGui::InputTextWithHint("##text", l == 0 ? "missing" : HE::loc::cellFromText(texts[0]).c_str(), &cell))
					{
						texts[l] = HE::loc::textFromCell(cell);
						st.dirty = true;
					}
					if (ImGui::IsItemDeactivatedAfterEdit()) wantFonts(table);
					EditorWidgets::helpForKey("String Table Editor/Text");
					if (empty) ImGui::PopStyleColor();
					ImGui::PopID();
				}
				if (ImGui::TableSetColumnIndex(columns - 1))
				{
					if (EditorWidgets::removeButton("x##row", ImVec2(ImGui::GetFrameHeight(), 0.0f))) removeRow = r;
					EditorWidgets::helpForKey("String Table Editor/Remove key");
				}
				ImGui::PopID();
			}
		ImGui::EndTable();
	}
	if (removeRow >= 0)
	{
		table.rows.erase(table.rows.begin() + removeRow);
		st.dirty = true;
	}
	if (removeLanguage >= 0)
	{
		table.languages.erase(table.languages.begin() + removeLanguage);
		for (auto& row : table.rows) row.second.erase(row.second.begin() + removeLanguage);
		st.dirty = true;
	}
	ImGui::End();
}
