#include "ProjectSettingsPanel.h"
#include <Diagnostics/HardwareInfo.h>   // the machine's suggested preset (Thema 337)
#include "EditorApplication.h"           // AppContext, ProjectManager
#include "EditorTheme.h"                 // rail accent bar
#include "EditorWidgets.h"               // Row:: label-above widgets + wrapped hint()
#include "EditorHelp.h"                  // "<page>/<label>" scopes for the tooltips
#include "NotificationStore.h"           // a settings write that fails has to say so
#include "EditorSettingsPanel.h"      // the engine-settings rows the graphics pages reuse
#include "EditorGraphics.h"           // project graphics <-> EditorConfig
#include "AudioMixerPanel.h"            // Audio > Buses is the mixer
#include "AppMetadataRows.h"             // icon file, icon preview, splash — shared with Export
#include <Application/AppIcon.h>         // the generated app icon + its preview
#include <Application/GameBackendRules.h> // the backend names a shipped build can name
#include <Renderer/UIFont.h>             // icon names, the plate colour parser, font scripts
#include <Localization/Localization.h>   // the languages the string tables carry
#include <Physics/CollisionLayers.h>     // the project collision matrix
#include <Project/ProjectSettings.h>     // Config/ProjectSettings.json
#include <HorizonScene/RvtLandscape.h>  // the Virtual Texture page: DebugInfo, wanted
#include <Net/RelayTransport.h>          // Multiplayer > Relay server: the field's parse check
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

#ifdef HE_IMGUI_ENABLED
#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>   // InputTextWithHint over std::string (layer names)
#endif

namespace ProjectSettingsPanel
{

static Page s_page          = Page::General;
static bool s_openRequested = false;

void requestOpen()          { s_openRequested = true; }
void requestOpen(Page page) { s_openRequested = true; s_page = page; }
bool takeOpenRequest()
{
	const bool r = s_openRequested;
	s_openRequested = false;
	return r;
}
Page requestedPage() { return s_page; }

#ifdef HE_IMGUI_ENABLED

namespace {

using EditorWidgets::hint;
namespace Row = EditorWidgets::Row;

// Every page starts the same way, and a page that draws its controls over a
// closed project would be writing into a ProjectData nobody saves.
ProjectData* openProject(AppContext& ctx)
{
	if (!ctx.projectManager || ctx.projectManager->currentProject().path.empty())
	{
		ImGui::TextDisabled("No project is open.");
		return nullptr;
	}
	return &ctx.projectManager->currentProject();
}

// The settings-file pages write through the moment an edit ENDS — the same
// split the .heproj pages make below: the model follows every keystroke, the
// file is written once per edit. Numbers are clamped first, so a "0" typed into
// the resolution field never reaches the file (fromJson would clamp it on the
// next open, but the panel would show a value the file does not hold).
void commitSettings(AppContext& ctx, ProjectData& p, const char* what)
{
	p.settings.clamp();
	if (!ctx.projectManager->saveProjectSettings())
		HE::Ed::notify(HE::Ed::NoteLevel::Critical,
		               std::string("Could not save the project's ") + what,
		               HE::projectSettingsPath(ctx.projectManager->projectRoot()).string());
}

// Said once per settings-file page, in the same words: where the value goes.
// `reads` is an optional amber line for a page whose values are read somewhere
// less obvious than "the export" — each page says where its numbers arrive.
void settingsFileHint(const char* reads)
{
	hint("Belongs to the project: saved in Config/ProjectSettings.json beside the "
	     ".heproj, and carried into the build you export.");
	if (reads && *reads)
	{
		ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.78f, 0.35f, 1.0f));
		ImGui::TextWrapped("%s", reads);
		ImGui::PopStyleColor();
	}
	ImGui::Spacing();
}


// ─── Project ▸ Permissions ───────────────────────────────────────────────────
// What this project's scripts may reach outside the project (plan, Block C).
// Three checkboxes, all off until somebody says otherwise, saved into the
// .heproj and carried into the exported build.
//
// They bind the EDITOR too, not just the export. A preview that may delete a
// stranger's directory while the shipped app may not is the worse of the two
// failures: it happens on the author's machine, before anything shipped.
void drawPermissionsPage(AppContext& ctx)
{
	HE::Ed::Help::Scope helpScope("Permissions");

	if (!ctx.projectManager || ctx.projectManager->currentProject().path.empty())
	{
		ImGui::TextDisabled("No project is open.");
		return;
	}
	ProjectData& p = ctx.projectManager->currentProject();

	EditorWidgets::hint("These belong to the project, not to the editor: they are saved in "
	                    "its .heproj and travel into the application you export. They also "
	                    "bind scripts you run here, so the preview can never do more than "
	                    "the shipped app.");
	ImGui::Spacing();

	bool changed = false;
	changed |= EditorWidgets::checkbox("Files outside the project", &p.allowFiles);
	EditorWidgets::helpForLabel("Files outside the project");
	EditorWidgets::hint("Off, a script reads and writes only inside the project's Saved folder. "
	                    "A file the person using the app picks in a dialog is always allowed, "
	                    "whatever this says — choosing it is the permission.");
	ImGui::Spacing();

	changed |= EditorWidgets::checkbox("Run other programs", &p.allowProcesses);
	EditorWidgets::helpForLabel("Run other programs");
	EditorWidgets::hint("Covers Run Program and Open URL. Finding out whether a program is "
	                    "installed needs no permission — that is how a script can tell "
	                    "somebody what it would need.");
	ImGui::Spacing();

	changed |= EditorWidgets::checkbox("Network access", &p.allowNetwork);
	EditorWidgets::helpForLabel("Network access");
	EditorWidgets::hint("Covers HTTP Get and HTTP Post. Off, they start nothing and "
	                    "answer ticket 0.");

	if (changed)
	{
		// Written through immediately rather than on some later Save: a
		// permission that is on in the panel and off on disk is the state that
		// makes somebody spend an hour on why their script still cannot read a
		// file. The runtime picks it up on the next call by itself (the api
		// dispatch refreshes perm::set from here).
		if (!ctx.projectManager->saveProject(p.path))
			// Problem, not Warning: the panel now says one thing and the file
			// another, and it stays that way until somebody acts.
			HE::Ed::notify(HE::Ed::NoteLevel::Critical,
			               "Could not save the project's permissions", p.path);
	}
}

// ─── Project ▸ Collision Layers ──────────────────────────────────────────────
// The sixteen named collision channels and the matrix that says which pairs may
// touch. A PROJECT setting, saved in the .heproj and carried into the exported
// build, exactly like Permissions above.
//
// The matrix is drawn as a TRIANGLE, not a square. The two halves of a symmetric
// matrix are the same answer written twice, and a square grid invites somebody
// to tick one and not the other and then wonder why nothing changed —
// CollisionLayerConfig writes both cells from either one, so the second half
// would be a mirror that cannot be edited independently anyway.
void drawCollisionLayersPage(AppContext& ctx)
{
	HE::Ed::Help::Scope helpScope("Collision Layers");

	if (!ctx.projectManager || ctx.projectManager->currentProject().path.empty())
	{
		ImGui::TextDisabled("No project is open.");
		return;
	}
	ProjectData&              p   = ctx.projectManager->currentProject();
	HE::CollisionLayerConfig& cfg = p.collisionLayers;
	constexpr int kCount = HE::CollisionLayerConfig::kCount;

	EditorWidgets::hint("A collision layer is a named channel. Every rigid body and every "
	                    "character sits in one (Details » Collision Layer), and the matrix "
	                    "below decides which pairs of channels the simulation lets touch. "
	                    "Belongs to the project: saved in its .heproj and carried into the "
	                    "build you export.");
	ImGui::Spacing();

	// Written per keystroke into the model so the matrix labels follow the
	// typing, and to the FILE when an edit ends — the same split the Application
	// page makes, for the same reason: a .heproj rewritten per character is a lot
	// of temp-file churn on a versioned file that has a watcher on it.
	bool commit = false;

	ImGui::SeparatorText("Names");
	EditorWidgets::hint("A layer keeps its number for good — that is what a scene stores — so "
	                    "renaming one relabels it everywhere and remaps nothing. Leave a name "
	                    "empty and it reads as \"Layer <n>\".");

	// Two layers per row: sixteen full-width rows made a page of mostly
	// "Layer <n>" placeholders, and a name is short anyway.
	if (ImGui::BeginTable("##collisionlayernames", 4,
	                      ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg))
	{
		const float idxW = ImGui::CalcTextSize("00").x + ImGui::GetStyle().CellPadding.x * 2.0f;
		ImGui::TableSetupColumn("##idx", ImGuiTableColumnFlags_WidthFixed, idxW);
		ImGui::TableSetupColumn("##name", ImGuiTableColumnFlags_WidthStretch);
		ImGui::TableSetupColumn("##idx2", ImGuiTableColumnFlags_WidthFixed, idxW);
		ImGui::TableSetupColumn("##name2", ImGuiTableColumnFlags_WidthStretch);
		constexpr int kHalf = (kCount + 1) / 2;
		for (int n = 0; n < kCount; ++n)
		{
			// Column-major, so the left column reads 0..7 and the right 8..15.
			const int i    = (n % 2 == 0) ? n / 2 : kHalf + n / 2;
			const int base = (n % 2) * 2;
			ImGui::PushID(i);
			if (n % 2 == 0) ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(base);
			ImGui::AlignTextToFramePadding();
			ImGui::TextDisabled("%d", i);
			ImGui::TableSetColumnIndex(base + 1);
			ImGui::SetNextItemWidth(-FLT_MIN);
			// The placeholder shows what an empty name READS BACK AS, which is
			// not "Layer <n>" for all sixteen: the five presets answer with
			// their built-in names. Asking a default-constructed config is the
			// only spelling of that which cannot drift from layerName() itself.
			static const HE::CollisionLayerConfig kDefaults;
			const std::string placeholder = kDefaults.layerName(i);
			std::string       name        = cfg.names[i];
			if (ImGui::InputTextWithHint("##layername", placeholder.c_str(), &name))
				cfg.setLayerName(i, name);
			// By key, not by label: the control has no literal label of its own —
			// sixteen rows share one row shape and the visible text is data.
			EditorWidgets::helpForKey("Collision Layers/Name");
			commit |= ImGui::IsItemDeactivatedAfterEdit();
			ImGui::PopID();
		}
		ImGui::EndTable();
	}

	ImGui::Spacing();
	ImGui::SeparatorText("Matrix");
	EditorWidgets::hint("Ticked means the pair collides, which is how every project starts. "
	                    "Clearing a box is what makes a channel pass through another one. "
	                    "The diagonal is a layer against itself.");

	// 17 columns: the row's name plus one per channel. Numbers in the header
	// rather than names — a sixteen-column grid has no room for words, and the
	// list above is the key from number to name.
	// The height is given EXPLICITLY because of ScrollX: a scrolling table with
	// an outer size of zero becomes a child that eats all the height left in the
	// page, which would put the button below it out of reach. Seventeen rows —
	// the header and the sixteen channels.
	const ImVec2 matrixSize(0.0f,
		ImGui::GetFrameHeightWithSpacing() * (kCount + 1) + ImGui::GetStyle().CellPadding.y * 2.0f);
	if (ImGui::BeginTable("##collisionmatrix", kCount + 1,
	                      ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg |
	                      ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_ScrollX,
	                      matrixSize))
	{
		ImGui::TableSetupColumn("##rowname", ImGuiTableColumnFlags_WidthFixed);
		for (int b = 0; b < kCount; ++b)
		{
			char head[8];
			std::snprintf(head, sizeof(head), "%d", b);
			ImGui::TableSetupColumn(head, ImGuiTableColumnFlags_WidthFixed);
		}
		// Scrolled sideways, the names column and the numbers have to stay: a
		// grid of unlabelled boxes is not something anyone can aim at.
		ImGui::TableSetupScrollFreeze(1, 1);
		ImGui::TableHeadersRow();

		for (int a = 0; a < kCount; ++a)
		{
			ImGui::PushID(a);
			ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(0);
			ImGui::AlignTextToFramePadding();
			ImGui::TextUnformatted(cfg.layerName(a).c_str());
			// Only the lower triangle carries a box. The upper half is the same
			// answer read the other way round; drawing it would be two controls
			// for one value.
			for (int b = 0; b <= a; ++b)
			{
				ImGui::TableSetColumnIndex(b + 1);
				ImGui::PushID(b);
				bool on = cfg.collides(a, b);
				if (ImGui::Checkbox("##cell", &on))
				{
					// setCollides, never matrix[][] by hand: it writes BOTH
					// cells, and Jolt does not promise which way round it asks.
					cfg.setCollides(a, b, on);
					commit = true;
				}
				if (ImGui::IsItemHovered())
					ImGui::SetTooltip("%s \xc3\x97 %s", cfg.layerName(a).c_str(),
					                  cfg.layerName(b).c_str());
				ImGui::PopID();
			}
			ImGui::PopID();
		}
		ImGui::EndTable();
	}

	ImGui::Spacing();
	// The way back. A matrix somebody has switched most of off is otherwise
	// 136 boxes to undo by hand, and "nothing collides any more" is exactly the
	// state somebody reaches while finding out what these do.
	if (EditorWidgets::button("Everything Collides"))
	{
		for (int a = 0; a < kCount; ++a)
			for (int b = 0; b <= a; ++b)
				cfg.setCollides(a, b, true);
		commit = true;
	}
	EditorWidgets::helpForLabel("Everything Collides");
	ImGui::TextDisabled("Ticks every box again. The names stay as they are.");

	if (commit)
	{
		if (!ctx.projectManager->saveProject(p.path))
			HE::Ed::notify(HE::Ed::NoteLevel::Critical,
			               "Could not save the project's collision layers", p.path);
		// And into the running simulation, so a matrix edited during play takes
		// effect where it can be seen. PhysicsWorld copies the matrix into the
		// filter Jolt holds and wakes every body, so a box already lying on a
		// floor that just stopped colliding does fall.
		else if (ctx.applyCollisionLayers)
			ctx.applyCollisionLayers();
	}
}

// ─── Project ▸ Application ───────────────────────────────────────────────────
// What the application IS to the system it lands on (plan A7): its icon, its
// identifier, its version. The icon is GENERATED from one of the built-in icons
// on a coloured plate — the export writes the .icns, the .ico and the .png from
// it — so a project has an icon on the day it is made and nobody produces the
// same picture three times.
//
// The preview is a real texture of the real bytes, rebuilt only when the answer
// changes: a picture of the icon rendered by some other code would be the one
// thing on this page that can lie.
void drawApplicationPage(AppContext& ctx)
{
	HE::Ed::Help::Scope helpScope("Application");

	if (!ctx.projectManager || ctx.projectManager->currentProject().path.empty())
	{
		ImGui::TextDisabled("No project is open.");
		return;
	}
	ProjectData& p = ctx.projectManager->currentProject();

	EditorWidgets::hint("These belong to the project: saved in its .heproj and written into "
	                    "the application you export.");
	ImGui::Spacing();

	// ── The icon ─────────────────────────────────────────────────────────────
	ImGui::SeparatorText("Icon");

	static const int     kPreviewPx = 128;

	// The model is written per keystroke (so the preview follows the typing), but
	// the FILE is written when an edit ends. A .heproj rewritten per character is
	// a lot of temp-file churn for one word, and it is a versioned file with a
	// watcher on it.
	bool commit = false;

	EditorWidgets::Row::inputText("Icon##appiconname", &p.appIconName);
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	EditorWidgets::helpForLabel("Icon");
	const bool nameOk = !p.appIconName.empty() && HE::uiIconCodepoint(p.appIconName) != 0;
	if (!p.appIconName.empty() && !nameOk)
		ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.35f, 1.0f),
		                   "No built-in icon is called that — the export writes none.");
	else
		ImGui::TextDisabled("One of the %zu built-in icons, by name. The same names "
		                    "<icon=…> uses in a label.", HE::uiIconCount());

	// A few names that contain what was typed, so somebody who half-remembers one
	// can find it without leaving the page. Ten is enough to recognise the
	// pattern; a full list of two thousand is a different panel.
	if (!p.appIconName.empty() && !nameOk)
	{
		std::string matches;
		int found = 0;
		for (std::size_t i = 0; i < HE::uiIconCount() && found < 10; ++i)
		{
			const char* n = HE::uiIconNameAt(i);
			if (std::strstr(n, p.appIconName.c_str()))
			{
				matches += (found++ ? ", " : "");
				matches += n;
			}
		}
		if (found) ImGui::TextDisabled("Did you mean: %s", matches.c_str());
	}
	ImGui::Spacing();

	{
		glm::vec4 col(0.12f, 0.44f, 0.78f, 1.0f);
		HE::uiParseRichColor(p.appIconColor, col);
		float rgb[3] = { col.r, col.g, col.b };
		if (EditorWidgets::Row::colorEdit3("Plate color##appiconcolor", rgb))
		{
			char hex[8];
			std::snprintf(hex, sizeof(hex), "#%02x%02x%02x",
			              (int)std::lround(std::clamp(rgb[0], 0.0f, 1.0f) * 255.0f),
			              (int)std::lround(std::clamp(rgb[1], 0.0f, 1.0f) * 255.0f),
			              (int)std::lround(std::clamp(rgb[2], 0.0f, 1.0f) * 255.0f));
			p.appIconColor = hex;
		}
		commit |= ImGui::IsItemDeactivatedAfterEdit();
	}
	EditorWidgets::helpForLabel("Plate color");
	ImGui::TextDisabled("The icon itself is white on a dark plate and near-black on a light "
	                    "one, so there is one color to choose and not two.");
	ImGui::Spacing();

	// ── …or a picture of the project's own ───────────────────────────────────
	// Drawn by the shared rows so the Export dialog shows the same thing.
	commit |= AppMetadataRows::drawIconFileRow(ctx, p);
	EditorWidgets::hint("A PNG of yours instead of the generated icon: every size and every "
	                    "container is made from it. Leave it empty to keep the generated one.");
	ImGui::Spacing();

	// ── The preview ──────────────────────────────────────────────────────────
	// The real bytes the export would write — file or glyph — so the one thing
	// on this page that could lie does not.
	if (const ImTextureID tex =
	        static_cast<ImTextureID>(AppMetadataRows::iconPreviewTexture(ctx, p, kPreviewPx)))
		ImGui::Image(tex, ImVec2((float)kPreviewPx, (float)kPreviewPx));
	else
		ImGui::TextDisabled("(no icon to show)");
	ImGui::Spacing();

	// ── Identity ─────────────────────────────────────────────────────────────
	ImGui::SeparatorText("Identity");
	EditorWidgets::Row::inputText("Bundle identifier##bundleid", &p.bundleId);
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	EditorWidgets::helpForLabel("Bundle identifier");
	EditorWidgets::hint("Empty derives com.horizonengine.<project>, which is what every "
	                    "export did before this field existed. Set it once you own a domain.");
	ImGui::Spacing();
	EditorWidgets::Row::inputText("Version##appversion", &p.appVersion);
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	EditorWidgets::helpForLabel("Version");
	ImGui::Spacing();

	// ── The file types this application owns ─────────────────────────────────
	ImGui::SeparatorText("File types");
	ImGui::TextWrapped("Which files belong to this application. The export declares them the "
	                   "way each system wants it: inside the bundle on macOS, as a .desktop "
	                   "and a MIME file on Linux, as a .reg on Windows. Installing the last "
	                   "two is an installer's job — the export writes what would be installed.");
	ImGui::Spacing();

	int removeAt = -1;
	for (std::size_t i = 0; i < p.documentTypes.size(); ++i)
	{
		HE::AppDocumentType& t = p.documentTypes[i];
		ImGui::PushID(static_cast<int>(i));
		EditorWidgets::Row::inputText("Extension##docext", &t.extension);
		commit |= ImGui::IsItemDeactivatedAfterEdit();
		if (i == 0) EditorWidgets::helpForLabel("Extension");
		if (!t.extension.empty() && !HE::heValidDocumentExtension(t.extension))
			ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.35f, 1.0f),
			                   "Letters and digits only, no dot, not starting with a digit — "
			                   "this one is skipped.");
		EditorWidgets::Row::inputText("Name##docname", &t.displayName);
		commit |= ImGui::IsItemDeactivatedAfterEdit();
		if (i == 0) EditorWidgets::helpForLabel("Name");
		EditorWidgets::Row::inputText("Icon##docicon", &t.iconName);
		commit |= ImGui::IsItemDeactivatedAfterEdit();
		if (i == 0) EditorWidgets::helpForLabel("Icon##doc");
		if (!t.iconName.empty() && HE::uiIconCodepoint(t.iconName) == 0)
			ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.35f, 1.0f),
			                   "No built-in icon is called that — the files wear the "
			                   "application's icon.");
		if (EditorWidgets::removeButton("Remove")) removeAt = static_cast<int>(i);
		EditorWidgets::helpForLabel("Remove");
		ImGui::Separator();
		ImGui::PopID();
	}
	if (removeAt >= 0)
	{
		p.documentTypes.erase(p.documentTypes.begin() + removeAt);
		commit = true;
	}
	if (EditorWidgets::button("Add file type"))
	{
		p.documentTypes.push_back({ "", "Document", "" });
		commit = true;
	}
	EditorWidgets::helpForLabel("Add file type");

	if (commit)
	{
		// Straight to disk, as on the other project pages: a value that is in the
		// panel and not in the file is the state somebody loses an evening to.
		if (!ctx.projectManager->saveProject(p.path))
			HE::Ed::notify(HE::Ed::NoteLevel::Critical,
			               "Could not save the project's application settings", p.path);
	}
}

// ─── Project ▸ Fonts ─────────────────────────────────────────────────────────
// Which scripts this project's text is written in. The atlas always carries
// Latin as it is actually written — umlauts, accents, the punctuation a text
// field produces on its own — so most projects never open this page. The two
// boxes here cost atlas area, which is the whole reason they are a question.
//
// The awkward part is honest and stays visible: the atlas is baked once per
// process and every renderer backend uploads it once, so a change reaches THIS
// editor session only after a restart. The page says which answer is live.
void drawFontsPage(AppContext& ctx)
{
	HE::Ed::Help::Scope helpScope("Fonts");

	if (!ctx.projectManager || ctx.projectManager->currentProject().path.empty())
	{
		ImGui::TextDisabled("No project is open.");
		return;
	}
	ProjectData& p = ctx.projectManager->currentProject();

	EditorWidgets::hint("These belong to the PROJECT: they are saved in its .heproj and "
	                    "travel into the application you export, which has to bake its own "
	                    "atlas on a machine that never saw this editor.");
	ImGui::Spacing();

	// ── Weight ───────────────────────────────────────────────────────────────
	ImGui::SeparatorText("Text weight");
	ImGui::TextWrapped("Which weight ordinary text is drawn in. Regular is what body text "
	                   "usually is, and it is what gives <b> in rich text something to be "
	                   "bolder than.");
	ImGui::Spacing();

	const bool wasBold = p.fontWeightBold;
	if (ImGui::RadioButton("Regular", !p.fontWeightBold)) p.fontWeightBold = false;
	EditorWidgets::helpForLabel("Regular");
	ImGui::Spacing();
	if (ImGui::RadioButton("Bold", p.fontWeightBold)) p.fontWeightBold = true;
	EditorWidgets::helpForLabel("Bold");
	ImGui::Indent();
	EditorWidgets::hint("What the engine has always drawn, so an older project keeps it "
	                    "until somebody says otherwise. With Bold as the base, <b> has "
	                    "nothing bolder to reach for and draws the same letters.");
	ImGui::Unindent();
	ImGui::Spacing();

	// No control, because there is nothing to decide: the icon face is baked the
	// first time a label asks for one, and a project that shows no icon never
	// pays for it. Said out loud anyway, because "how do I get an icon" is a
	// question this page is where somebody looks for.
	ImGui::SeparatorText("Icons");
	ImGui::TextWrapped("%zu icons are built in, written as <icon=name> in a rich text "
	                   "label (<icon=home>, <icon=settings>, <icon=save>). They are baked "
	                   "only once a label actually asks for one, so a project without "
	                   "icons carries none of it.",
	                   HE::uiIconCount());
	ImGui::Spacing();

	ImGui::SeparatorText("Scripts");
	ImGui::TextWrapped("Every project gets Latin: A to Z, the umlauts and accents of "
	                   "Latin-1, the Central European letters of Latin Extended-A, the "
	                   "typographic quotes and dashes, and the Euro sign. The two below "
	                   "are added on top and cost room in the atlas.");
	EditorWidgets::hint("Any other character is added when a text first needs it: from the font the text "
	                    "is in, else from a font of the project that is named for a language "
	                    "(\"Noto.ja\", \"Noto.ar\"), else from the system the game runs on. Import such "
	                    "a font for every language your game ships in that these letters do not cover: "
	                    "the system's look different on every machine.");
	ImGui::Spacing();

	const std::uint32_t before = p.fontScripts;
	bool greek    = (p.fontScripts & HE::UIFontScriptGreek)    != 0;
	bool cyrillic = (p.fontScripts & HE::UIFontScriptCyrillic) != 0;

	if (ImGui::Checkbox("Greek", &greek))
		p.fontScripts = greek ? (p.fontScripts | HE::UIFontScriptGreek)
		                      : (p.fontScripts & ~HE::UIFontScriptGreek);
	EditorWidgets::helpForLabel("Greek");
	ImGui::Spacing();

	if (ImGui::Checkbox("Cyrillic", &cyrillic))
		p.fontScripts = cyrillic ? (p.fontScripts | HE::UIFontScriptCyrillic)
		                         : (p.fontScripts & ~HE::UIFontScriptCyrillic);
	EditorWidgets::helpForLabel("Cyrillic");
	ImGui::Spacing();

	if (p.fontScripts != before || p.fontWeightBold != wasBold)
	{
		// Straight to disk, like the permissions page: a setting that is on in
		// the panel and off in the file is the state somebody spends an evening on.
		if (!ctx.projectManager->saveProject(p.path))
			HE::Ed::notify(HE::Ed::NoteLevel::Critical,
			               "Could not save the project's font settings", p.path);
	}

	// What this session actually baked, said plainly. Asking for what is already
	// live answers yes, and then there is nothing to report.
	ImGui::Spacing();
	ImGui::Separator();
	ImGui::Spacing();
	const bool weightLive = HE::uiSetFontWeightBold(p.fontWeightBold);
	if (!HE::uiSetFontScripts(p.fontScripts) || !weightLive)
	{
		ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.78f, 0.35f, 1.0f));
		ImGui::TextWrapped("Saved, but not drawn yet: this editor session already baked its "
		                   "font atlas, and every renderer holds that one texture. Restart "
		                   "the editor to see the change. An exported application bakes on "
		                   "its own start and needs no restart.");
		ImGui::PopStyleColor();
	}
	else
	{
		const HE::BakedUIFont& f = HE::sharedUIFont();
		ImGui::TextDisabled("Live: %zu characters in a %d x %d atlas, %s.",
		                    f.glyphs.size(), f.atlasW, f.atlasH,
		                    HE::uiFontWeightBold() ? "bold" : "regular");
	}
}

// ─── Game ▸ General ──────────────────────────────────────────────────────────
// What the project is called and where it starts. The NAME is the .heproj's
// file name and is shown, not edited — renaming a project is a file operation
// with a hub of its own. The TITLE is what the game calls itself to a player
// (settings file); the startup scene is the manifest's.

// The project's scenes, Content-relative, for the startup-scene picker.
// Scanned when the page is entered and on Refresh, never per frame: a walk over
// a large project's Content folder is not something to do sixty times a second.
std::vector<std::string> s_sceneList;
std::string              s_sceneListRoot;   // the project the list was made for

void rescanScenes(const std::string& projectRoot)
{
	s_sceneList.clear();
	s_sceneListRoot = projectRoot;
	namespace fs = std::filesystem;
	std::error_code ec;
	const fs::path content = fs::path(projectRoot) / "Content";
	if (!fs::is_directory(content, ec)) return;
	for (fs::recursive_directory_iterator it(content, fs::directory_options::skip_permission_denied, ec), end;
	     !ec && it != end; it.increment(ec))
	{
		if (!it->is_regular_file(ec) || it->path().extension() != ".hescene") continue;
		s_sceneList.push_back(fs::relative(it->path(), content, ec).generic_string());
	}
	std::sort(s_sceneList.begin(), s_sceneList.end());
}

void drawGeneralPage(AppContext& ctx)
{
	HE::Ed::Help::Scope helpScope("Project General");
	ProjectData* pp = openProject(ctx);
	if (!pp) return;
	ProjectData& p = *pp;
	const std::string root = ctx.projectManager->projectRoot();
	if (s_sceneListRoot != root) rescanScenes(root);

	settingsFileHint(nullptr);

	ImGui::SeparatorText("Name");
	Row::labelText("Project name", "%s", p.name.c_str());
	ImGui::TextDisabled("The .heproj's file name. Shown here, changed in the Project Hub.");
	ImGui::Spacing();

	bool commit = false;
	Row::inputText("Title##gametitle", &p.settings.game.title);
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	hint("What the game calls itself to a player: the packaged game's window title "
	     "and the name a launcher shows (the .app's display name, the .desktop "
	     "entry). Empty means the project name. The folder, the .hpak and the "
	     "save directory keep the project name whatever this says.");
	ImGui::Spacing();

	// ── Splash ───────────────────────────────────────────────────────────────
	// The rows are shared with the Export dialog (AppMetadataRows), which is
	// also why they write into p.settings and commit through the same path.
	ImGui::SeparatorText("Splash");
	commit |= AppMetadataRows::drawSplashRows(ctx, p, /*compact=*/false);
	ImGui::Spacing();

	// ── Static entities ──────────────────────────────────────────────────────
	ImGui::SeparatorText("Performance");
	commit |= EditorWidgets::checkbox("Cook static entities##cookstatic", &p.settings.game.cookStaticEntities);
	hint("On export, finds the meshes that never change while the game runs and ships that list "
	     "with each scene. The game then draws them from a flat block instead of walking every "
	     "entity each frame. A script, animation or physics body added at run time, or a moved "
	     "object, hands the entity back to normal handling by itself. The editor is not affected.");
	ImGui::Spacing();

	// ── Language ─────────────────────────────────────────────────────────────
	ImGui::SeparatorText("Language");
	{
		// What the string tables carry, plus the saved one when they do not: a
		// table that is missing today must not silently change the project.
		std::string& chosen = p.settings.game.defaultLanguage;
		std::vector<std::string> codes = HE::loc::languages();
		if (!chosen.empty() && std::find(codes.begin(), codes.end(), chosen) == codes.end())
			codes.push_back(chosen);
		std::vector<std::string> shown{ "The player's system language" };
		for (const std::string& c : codes) shown.push_back(HE::loc::nativeName(c) + " (" + c + ")");
		std::vector<const char*> names;
		for (const std::string& s : shown) names.push_back(s.c_str());
		int current = static_cast<int>(std::find(codes.begin(), codes.end(), chosen) - codes.begin()) + 1;
		if (chosen.empty()) current = 0;
		if (Row::combo("Default language##defaultlanguage", &current, names.data(), static_cast<int>(names.size())))
		{
			chosen = current == 0 ? std::string() : codes[static_cast<std::size_t>(current) - 1];
			commit = true;
		}
	}
	hint("What a new player starts in, until they choose a language in the game's own menu. "
	     "The list is what the project's string tables carry (a .csv with a column per language).");
	ImGui::Spacing();

	// ── Local players ────────────────────────────────────────────────────────
	ImGui::SeparatorText("Players");
	commit |= Row::sliderInt("Local players##localplayers", &p.settings.game.localPlayers, 1,
	                         HE::ProjectGameSettings::kMaxLocalPlayers);
	hint("How many people play on this machine (couch co-op). The engine makes one Player per "
	     "local player when play starts: several instances of your Player class, or one per class "
	     "when there are several. Player 2 and up read their own gamepad; player 1 also has the "
	     "keyboard and mouse.");
	ImGui::Spacing();

	// ── Fixed tick ───────────────────────────────────────────────────────────
	ImGui::SeparatorText("Fixed tick");
	Row::dragFloat("Fixed timestep##fixedtimestep", &p.settings.game.fixedTimestep, 0.0005f,
	               HE::ProjectGameSettings::kMinFixedTimestep, HE::ProjectGameSettings::kMaxFixedTimestep,
	               "%.4f s");
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	hint("The step of every object's Fixed Tick (onFixedTick), in game seconds. A frame runs as many "
	     "whole steps as it holds, so the logic in there advances at the same rate whatever the frame "
	     "rate. 0.0167 s (60 a second) is the default.");
	commit |= Row::sliderInt("Max fixed steps##maxfixedsteps", &p.settings.game.maxFixedSteps, 1,
	                         HE::ProjectGameSettings::kMaxFixedSteps);
	hint("How many Fixed Ticks one frame may run before the rest of its time is dropped, so a long "
	     "frame cannot pile up ever more catch-up work. Multiplied by the time scale when the game "
	     "runs faster than real time.");
	ImGui::Spacing();

	// ── Startup scene ────────────────────────────────────────────────────────
	// The manifest's, not the settings file's: the .heproj has carried it since
	// the first project, and an export profile may still override it per build.
	ImGui::SeparatorText("Startup scene");
	if (p.appProject)
	{
		ImGui::TextDisabled("An application has no world and loads no scene.");
	}
	else
	{
		namespace fs = std::filesystem;
		std::error_code ec;
		std::string current;
		if (!p.startupScene.empty())
			current = fs::relative(p.startupScene, fs::path(root) / "Content", ec).generic_string();
		const char* preview = current.empty() ? "(none)" : current.c_str();
		// Label above the control like the Row helpers draw theirs; the combo
		// itself is unlabelled, so the help is asked for by name below.
		// In the label column when the page has one: the name left, the list
		// in the value column like every other row, Rescan after it.
		const bool inlineRow = Row::labelCell("Scene");
		if (!inlineRow) ImGui::TextUnformatted("Scene");
		const float rescanW = ImGui::CalcTextSize("Rescan").x + ImGui::GetStyle().FramePadding.x * 2.0f;
		ImGui::SetNextItemWidth(-(rescanW + ImGui::GetStyle().ItemSpacing.x));
		if (ImGui::BeginCombo("##startupscene", preview))
		{
			for (const std::string& s : s_sceneList)
			{
				const bool selected = s == current;
				if (ImGui::Selectable(s.c_str(), selected))
				{
					p.startupScene = (fs::path(root) / "Content" / s).string();
					if (!ctx.projectManager->saveProject(p.path))
						HE::Ed::notify(HE::Ed::NoteLevel::Critical,
						               "Could not save the project's startup scene", p.path);
				}
				if (selected) ImGui::SetItemDefaultFocus();
			}
			ImGui::EndCombo();
		}
		EditorWidgets::helpForKey("Project General/Scene");
		ImGui::SameLine();
		if (EditorWidgets::button("Rescan")) rescanScenes(root);
		EditorWidgets::helpForLabel("Rescan");
		hint("The scene the game opens with, and the one the editor opens on "
		                    "load. An export profile may name a different one for its build.");
	}

	if (commit) commitSettings(ctx, p, "general settings");
}

// ─── Project ▸ Game Window ────────────────────────────────────────────────────
// What the packaged build boots with. Until a project says otherwise the export
// takes the editor's Preferences (the way it always has); the switch at the top
// is what makes the rows below the project's word instead.
void drawRenderDefaultsPage(AppContext& ctx)
{
	HE::Ed::Help::Scope helpScope("Render Defaults");
	ProjectData* pp = openProject(ctx);
	if (!pp) return;
	ProjectData& p = *pp;
	HE::ProjectRenderDefaults& r = p.settings.renderDefaults;

	settingsFileHint(nullptr);

	bool commit = false;
	if (EditorWidgets::checkbox("Use the editor's settings", &r.useEditorSettings))
		commit = true;
	hint("On, the packaged build boots with the window and backend this editor's "
	     "Export dialog says — the way every export has worked so far. "
	     "Off, the rows below are the project's answer on every machine: the "
	     "Export dialog shows them and writes them into the build's config.json. "
	     "How the game looks (anti-aliasing, bloom, GI…) is on the Quality, "
	     "Post-Processing and Reflections & GI pages.");
	ImGui::Spacing();

	ImGui::BeginDisabled(r.useEditorSettings);
	ImGui::SeparatorText("Window");
	// Drags, not typed fields: the number centred like every other value on the
	// page; double-click still types one in.
	Row::dragInt("Width##winw", &r.windowWidth, 1.0f, HE::ProjectRenderDefaults::kMinWindowEdge,
	             HE::ProjectRenderDefaults::kMaxWindowEdge);
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	Row::dragInt("Height##winh", &r.windowHeight, 1.0f, HE::ProjectRenderDefaults::kMinWindowEdge,
	             HE::ProjectRenderDefaults::kMaxWindowEdge);
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	{
		static const char* const kModes[] = { "Windowed", "Fullscreen", "Borderless" };
		int mode = 1;
		for (int i = 0; i < 3; ++i) if (r.windowMode == kModes[i]) mode = i;
		if (Row::combo("Window mode##winmode", &mode, kModes, 3))
		{
			r.windowMode = kModes[mode];
			commit = true;
		}
	}
	if (EditorWidgets::checkbox("VSync", &r.vsync)) commit = true;
	ImGui::Spacing();

	ImGui::SeparatorText("Backend");
	{
		// Every backend SOME target can ship — the project does not know yet
		// which platform it will be exported for, and a name the runtime lacks
		// falls back to its platform default at start, with a line in the log.
		std::vector<const char*> names = { "(platform default)" };
		for (const char* platform : { "macOS", "Windows", "Linux" })
			for (const char* b : HE::BackendRules::choicesFor(platform))
				if (std::find_if(names.begin(), names.end(),
				                 [b](const char* n) { return std::strcmp(n, b) == 0; }) == names.end())
					names.push_back(b);
		int current = 0;
		for (std::size_t i = 1; i < names.size(); ++i)
			if (r.backend == names[i]) current = static_cast<int>(i);
		if (Row::combo("Graphics backend##backend", &current, names.data(),
		               static_cast<int>(names.size())))
		{
			r.backend = current == 0 ? std::string() : names[current];
			commit = true;
		}
	}
	hint("A backend the target platform cannot create falls back to its "
	                    "default at start. Leave it on the default unless a build needs one.");
	ImGui::EndDisabled();

	if (commit) commitSettings(ctx, p, "render defaults");
}

// ─── World ▸ Quality ─────────────────────────────────────────────────────────
// One word instead of a dozen sliders. A preset (HE::QualityPreset) writes the
// cost-driving values of the project's graphics and shadows; the regulators below
// are those same values, so a preset and a single change are one model and the
// preset reads Custom the moment a value leaves its table. The page edits the
// same members the Post-Processing / Reflections & GI pages and the Shadows page
// do — nothing here is a second copy.
//
// While the project does not set its own graphics, the regulators show what the
// editor draws with right now (the user's values), so nothing jumps; the first
// preset or change turns the project's own graphics on, starting from those.
void drawQualityPage(AppContext& ctx)
{
	HE::Ed::Help::Scope helpScope("Quality");
	ProjectData* pp = openProject(ctx);
	if (!pp) return;
	ProjectData& p = *pp;
	HE::ProjectGraphics&       g  = p.settings.graphics;
	HE::ProjectShadowSettings& sh = p.settings.shadows;

	settingsFileHint(g.enabled ? nullptr
		: "This project does not set its own graphics yet: the values below are what your editor "
		  "draws with. Picking a preset or changing a value makes them the project's.");
	hint("A preset sets shadows, anti-aliasing, resolution, ambient occlusion, reflections, global "
	     "illumination and texture detail together. Change one value and the preset reads Custom. "
	     "Bloom, depth of field and the look of the picture stay on their own pages.");

	// What the controls edit: the project's block, or the editor's values until it has one.
	HE::ProjectGraphics       work = g;
	HE::ProjectShadowSettings wsh  = sh;
	if (!g.enabled) EditorGraphics::capture(ctx.editorConfig, work);

	bool edited = false;
	ImGui::SeparatorText("Preset");
	{
		static const char* const kNames[] = { "Low", "Medium", "High", "Ultra", "Custom" };
		int cur = static_cast<int>(HE::detectQualityPreset(work, wsh));
		if (Row::combo("Quality preset##qpreset", &cur, kNames, 5))
		{
			// Custom is what a moved value reads as; picking it keeps the values as they are.
			if (cur != static_cast<int>(HE::QualityPreset::Custom))
			{
				HE::applyQualityPreset(static_cast<HE::QualityPreset>(cur), work, wsh);
				edited = true;
			}
		}
	}
	hint("Low and Medium save frame time for slower machines, High is the everyday setting, "
	     "Ultra turns every effect up. Scripts can change the player's choice at run time "
	     "(Set Quality Level with Overall).");
	{
		// A suggestion from the hardware (Thema 337), not a setting: nothing is applied from it.
		const HE::HardwareInfo hw = HE::hardwareInfo();
		hint(("This machine suggests " + std::string(HE::qualityPresetName(HE::recommendQualityPreset(hw))) + " ("
		      + HE::recommendQualityReason(hw) + "). Only a suggestion; Preferences \xC2\xBB Hardware lists the machine.").c_str());
	}
	ImGui::Spacing();

	static const char* const kLevel[] = { "Low", "Medium", "High" };

	ImGui::SeparatorText("Resolution and edges");
	{
		static const char* const kAA[] = { "Off", "FXAA", "SMAA", "TAA", "MetalFX" };
		int aa = std::clamp(work.antiAliasing, 0, 4);
		if (Row::combo("Anti-aliasing##qaa", &aa, kAA, 5)) { work.antiAliasing = aa; edited = true; }
		edited |= Row::sliderFloat("Render scale##qscale", &work.renderScale, 0.25f, 2.0f, "%.2f");
	}
	hint("Below 1 draws at a lower resolution and upscales; above 1 supersamples. "
	     "Methods a backend cannot do fall back to a simpler one.");
	ImGui::Spacing();

	ImGui::SeparatorText("Shadows");
	{
		static const char* const kRes[]  = { "512", "1024", "2048", "4096", "8192" };
		static const int         kResV[] = { 512, 1024, 2048, 4096, 8192 };
		int cur = 2;
		for (int i = 0; i < 5; ++i) if (wsh.resolution == kResV[i]) cur = i;
		if (Row::combo("Shadow resolution##qshres", &cur, kRes, 5)) { wsh.resolution = kResV[cur]; edited = true; }
		edited |= Row::dragFloat("Shadow distance##qshdist", &wsh.distance, 1.0f, 1.0f,
		                         HE::ProjectShadowSettings::kMaxDistance, "%.0f m");
		edited |= Row::sliderInt("Shadow cascades##qshcasc", &wsh.cascadeCount, 1,
		                         HE::ProjectShadowSettings::kMaxCascades);
	}
	hint("The same values as the Shadows page, which also holds the bias settings. "
	     "Metal and OpenGL draw cascades; the other backends ignore them.");
	ImGui::Spacing();

	ImGui::SeparatorText("Screen effects");
	edited |= EditorWidgets::checkbox("Ambient occlusion##qssao", &work.ssaoEnabled);
	edited |= EditorWidgets::checkbox("Screen-space reflections##qssr", &work.ssrEnabled);
	if (work.ssrEnabled)
	{
		int q = std::clamp(work.ssrQuality, 0, 2);
		if (Row::combo("Reflection quality##qssrq", &q, kLevel, 3)) { work.ssrQuality = q; edited = true; }
	}
	edited |= EditorWidgets::checkbox("Global illumination##qgi", &work.giEnabled);
	if (work.giEnabled)
	{
		int q = std::clamp(work.giShadowQuality, 0, 2);
		if (Row::combo("GI shadow quality##qgiq", &q, kLevel, 3)) { work.giShadowQuality = q; edited = true; }
	}
	edited |= EditorWidgets::checkbox("GI reflections##qgirefl", &work.giReflectionsEnabled);
	if (work.giReflectionsEnabled)
	{
		int q = std::clamp(work.giReflQuality, 0, 2);
		if (Row::combo("GI reflection quality##qgireflq", &q, kLevel, 3)) { work.giReflQuality = q; edited = true; }
		edited |= Row::sliderInt("GI reflection bounces##qgibounce", &work.giReflBounces, 1, 4);
	}
	hint("Each effect is used only where the backend can do it (capability-gated). "
	     "Intensity, radius and the rest are on Reflections & GI.");
	ImGui::Spacing();

	ImGui::SeparatorText("Asset detail");
	{
		int t = std::clamp(work.textureQuality, 0, 2);
		if (Row::combo("Texture quality##qtex", &t, kLevel, 3)) { work.textureQuality = t; edited = true; }
		int m = std::clamp(work.materialQuality, 0, 2);
		if (Row::combo("Material quality##qmat", &m, kLevel, 3)) { work.materialQuality = m; edited = true; }
	}
	hint("Texture quality keeps material textures off their finest one or two mip levels "
	     "(Metal today; a texture with no mip chain does not change). Material quality gives "
	     "procedural noise in materials fewer octaves at Low and Medium, and the Quality "
	     "Level node in a material graph reads it.");
	ImGui::Spacing();

	// Not part of the preset: the project's switch for the game's frame-time governor.
	ImGui::SeparatorText("Automatic quality");
	bool autoEdited = false;
	{
		HE::ProjectAutoQuality aq = p.settings.autoQuality;
		static const char* const kAutoLevel[] = { "Low", "Medium", "High", "Ultra" };
		autoEdited |= EditorWidgets::checkbox("Automatic quality##qauto", &aq.enabled);
		if (aq.enabled)
		{
			autoEdited |= Row::dragFloat("Target frame rate##qautofps", &aq.targetFps, 1.0f,
			                             HE::ProjectAutoQuality::kMinFps,
			                             HE::ProjectAutoQuality::kMaxFps, "%.0f fps");
			if (Row::combo("Lowest level##qautomin", &aq.minLevel, kAutoLevel, 4)) autoEdited = true;
			if (Row::combo("Highest level##qautomax", &aq.maxLevel, kAutoLevel, 4)) autoEdited = true;
			aq.maxLevel = std::max(aq.maxLevel, aq.minLevel);
		}
		if (autoEdited) p.settings.autoQuality = aq;
	}
	hint("In the game only: when the frame rate stays below the target for a couple of "
	     "seconds the quality steps down one level, and after a long steady stretch it tries "
	     "one level up again. A player who picks a preset turns it off. The editor viewport never changes "
	     "level by itself.");

	// The model follows every change; the file is written once, when no control is held.
	static bool s_dirty = false;
	if (edited)
	{
		work.enabled = true;
		work.preset  = HE::detectQualityPreset(work, wsh);
		g  = work;
		sh = wsh;
		s_dirty = true;
	}
	if (autoEdited) s_dirty = true;
	if (s_dirty && !ImGui::IsAnyItemActive())
	{
		s_dirty = false;
		commitSettings(ctx, p, "quality settings");
	}
}

// ─── Project ▸ Source Control ────────────────────────────────────────────────
// ─── World ▸ Shadows ─────────────────────────────────────────────────────
// The directional light's cascaded shadow maps. The defaults are the constants
// the extractor has always used, so a project that never opens this page draws
// exactly what it drew.
void drawShadowsPage(AppContext& ctx)
{
	HE::Ed::Help::Scope helpScope("Shadows");
	ProjectData* pp = openProject(ctx);
	if (!pp) return;
	ProjectData& p = *pp;
	HE::ProjectShadowSettings& s = p.settings.shadows;

	settingsFileHint(nullptr);
	hint("Read by the renderer as you edit: the viewport follows every change here, "
	     "and the exported build reads the same file.");

	bool commit = false;
	ImGui::SeparatorText("Cascades");
	Row::dragFloat("Shadow distance##shadowdist", &s.distance, 1.0f, 1.0f,
	               HE::ProjectShadowSettings::kMaxDistance, "%.0f m");
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	Row::sliderInt("Cascades##cascades", &s.cascadeCount, 1, HE::ProjectShadowSettings::kMaxCascades);
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	{
		static const char* const kRes[] = { "512", "1024", "2048", "4096", "8192" };
		static const int         kResV[] = { 512, 1024, 2048, 4096, 8192 };
		int cur = 2;
		for (int i = 0; i < 5; ++i) if (s.resolution == kResV[i]) cur = i;
		if (Row::combo("Resolution##shadowres", &cur, kRes, 5))
		{
			s.resolution = kResV[cur];
			commit = true;
		}
	}
	Row::sliderFloat("Split blend##lambda", &s.splitLambda, 0.0f, 1.0f, "%.2f");
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	hint("0 spaces the cascades evenly, 1 logarithmically: more of the map "
	                    "near the camera, where a texel covers the least ground.");
	ImGui::Spacing();

	ImGui::SeparatorText("Bias");
	Row::dragFloat("Slope bias##slopebias", &s.slopeBias, 0.0001f, 0.0f, 0.1f, "%.4f");
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	Row::dragFloat("Minimum bias##minbias", &s.minBias, 0.0001f, 0.0f, 0.1f, "%.4f");
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	hint("Too little and surfaces stripe with their own shadow (acne); too "
	                    "much and shadows float away from what casts them (peter-panning).");

	if (commit) commitSettings(ctx, p, "shadow settings");
}

// ─── World ▸ Virtual Texture ─────────────────────────────────────────────────
// The landscape's material rendered ONCE into pages of a shared pool and only read afterwards: the shader that paints it
// runs when something changes (a stroke, a parameter), not every frame. Off by default: a project that never opens this
// page draws exactly what it drew. Thema 333, docs/rvt-design-2026-11-04.md.
void drawVirtualTexturePage(AppContext& ctx)
{
	HE::Ed::Help::Scope helpScope("Virtual Texture");
	ProjectData* pp = openProject(ctx);
	if (!pp) return;
	ProjectData& p = *pp;
	HE::ProjectRvtSettings& s = p.settings.rvt;

	settingsFileHint(nullptr);
	const bool supported = ctx.renderer && ctx.renderer->GetCapabilities().supportsRvt;
	if (!supported)
		hint("This graphics backend cannot draw from virtual texture pages (the software renderer does not; "
		     "OpenGL needs 25 texture units, Vulkan a device that allows 21 samplers per stage). The settings are saved with "
		     "the project and ignored here: the landscape keeps drawing its own material.");
	{
		const char* env = std::getenv("HE_RVT");
		if (env && *env)
		{
			ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.78f, 0.35f, 1.0f));
			ImGui::TextWrapped("HE_RVT=%s is set in the environment and overrides the global switch.", env);
			ImGui::PopStyleColor();
		}
	}

	bool commit = false;
	ImGui::SeparatorText("Landscape");
	hint("On or off is the editor's global switch (Preferences > Display > Runtime Virtual Texture) and, in the game, its "
	     "config.json; this page is how this project tunes it.");
	if (EditorWidgets::checkbox("Native near view on tile landscapes", &s.tileNativeNear)) commit = true;
	hint("Close to the camera the ground keeps its own material (as sharp as the material is). Off by default: a Tile "
	     "Landscape's patches are 128 m and larger, so far more ground than the near radius leaves the pages.");

	ImGui::SeparatorText("Pool");
	{
		static const int kPages[] = { 128, 256, 512, 1024, 2048 };
		static const char* const kNames[] = { "128 pages  (27 MB)", "256 pages  (54 MB)", "512 pages  (108 MB)",
		                                      "1024 pages  (216 MB)", "2048 pages  (432 MB)" };
		int cur = 0;   // below the smallest preset the smallest entry shows
		for (int i = 0; i < 5; ++i) if (s.poolPages >= kPages[i]) cur = i;   // a hand-edited value shows as the size below it
		if (Row::combo("Pool size##rvtpool", &cur, kNames, 5))
		{
			s.poolPages = kPages[cur];
			commit = true;
		}
	}
	{
		static const float kTexel[] = { 0.015625f, 0.03125f, 0.0625f, 0.125f, 0.25f, 0.5f, 1.0f };
		static const char* const kNames[] = { "1.6 cm  (finest)", "3.1 cm", "6.3 cm", "12.5 cm", "25 cm", "50 cm", "1 m  (coarsest)" };
		int cur = 0;
		for (int i = 0; i < 7; ++i) if (s.metersPerTexel >= kTexel[i] * 0.99f) cur = i;
		if (Row::combo("Texel size##rvttexel", &cur, kNames, 7))
		{
			s.metersPerTexel = kTexel[cur];
			commit = true;
		}
	}
	hint("A change of either rebuilds the pool and repaints every page: pick them once, not while looking at the result.");
	ImGui::Spacing();

	ImGui::SeparatorText("Streaming");
	Row::dragFloat("Near radius##rvtnear", &s.nearRadiusM, 1.0f, HE::ProjectRvtSettings::kMinRadius,
	               HE::ProjectRvtSettings::kMaxRadius, "%.0f m");
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	Row::sliderInt("Pages per frame##rvtbudget", &s.maxPagesPerFrame, HE::ProjectRvtSettings::kMinPagesPerFrame,
	               HE::ProjectRvtSettings::kMaxPagesPerFrame);
	commit |= ImGui::IsItemDeactivatedAfterEdit();

	if (commit) commitSettings(ctx, p, "virtual texture settings");

	// ── What the driver is doing right now (a snapshot: nothing here points into it) ──
	ImGui::Spacing();
	ImGui::SeparatorText("Status");
	const HE::landscape::RvtLandscape::DebugInfo d = ctx.rvtDebugInfo ? ctx.rvtDebugInfo() : HE::landscape::RvtLandscape::DebugInfo{};
	if (!d.running)
	{
		ImGui::TextDisabled("%s", supported ? "Not running: the global switch is off, or the scene has no tile landscape."
		                                    : "Not running: this backend has no virtual texture.");
		return;
	}
	ImGui::Text("Pool: %u of %u pages in use, %u stale", d.resident, d.poolSlots, d.stale);
	if (d.starved)
	{
		ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.78f, 0.35f, 1.0f));
		ImGui::TextWrapped("The pool is too small for what the camera sees (%u requests found no free page): raise the pool size "
		                   "or lower the activation radius.", d.starved);
		ImGui::PopStyleColor();
	}
	ImGui::Text("Last painting: %u page(s) in %.1f ms  (%llu painted in all)", d.lastPagesPainted, d.lastPaintMs,
	            static_cast<unsigned long long>(d.pagesPaintedTotal));

	if (d.gridSide > 0)
	{
		// The finest level of the nearest landscape, one cell a page: dark = not there, green = painted, orange = painted
		// but stale (a change under it is waiting for the budget).
		ImGui::Spacing();
		ImGui::TextDisabled("Pages at the finest level, nearest landscape (%d x %d, %.0f m a page)", d.gridSide, d.gridSide,
		                    static_cast<double>(d.metersPerPage));
		const float box  = std::min(ImGui::GetContentRegionAvail().x, 260.0f);
		const float cell = std::max(1.0f, std::floor(box / float(d.gridSide)));
		const ImVec2 origin = ImGui::GetCursorScreenPos();
		const float  side   = cell * float(d.gridSide);
		ImDrawList* dl = ImGui::GetWindowDrawList();
		dl->AddRectFilled(origin, ImVec2(origin.x + side, origin.y + side), IM_COL32(28, 30, 36, 255));
		const float gap = cell > 3.0f ? 1.0f : 0.0f;
		for (int y = 0; y < d.gridSide; ++y)
			for (int x = 0; x < d.gridSide; ++x)
			{
				const uint8_t v = d.grid[size_t(y) * size_t(d.gridSide) + size_t(x)];
				if (!v) continue;
				const ImVec2 a(origin.x + cell * float(x), origin.y + cell * float(y));
				dl->AddRectFilled(a, ImVec2(a.x + cell - gap, a.y + cell - gap),
				                  v == 2 ? IM_COL32(236, 150, 50, 255) : IM_COL32(70, 190, 110, 255));
			}
		ImGui::Dummy(ImVec2(side, side));
	}
}

// ─── Physics ▸ Simulation ────────────────────────────────────────────────────
void drawSimulationPage(AppContext& ctx)
{
	HE::Ed::Help::Scope helpScope("Physics");
	ProjectData* pp = openProject(ctx);
	if (!pp) return;
	ProjectData& p = *pp;
	HE::ProjectPhysicsSettings& ph = p.settings.physics;

	settingsFileHint(nullptr);
	hint("Read when a simulation starts, in the editor's Play as in the exported "
	     "build. Gravity also reaches a simulation that is already running.");

	bool commit = false;
	ImGui::SeparatorText("Step");
	Row::sliderInt("Fixed rate##fixedhz", &ph.fixedHz,
	               HE::ProjectPhysicsSettings::kMinHz, HE::ProjectPhysicsSettings::kMaxHz, "%d Hz");
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	hint("How many simulation steps a second of game time is cut into, "
	                    "whatever the frame rate. 60 is what every project has run at. "
	                    "Below about 40 Hz a step is longer than the physics engine likes "
	                    "and is split into several collision steps automatically.");
	ImGui::Spacing();

	ImGui::SeparatorText("Threads");
	Row::sliderInt("Physics threads##physthreads", &ph.threads,
	               0, HE::ProjectPhysicsSettings::kMaxThreads, ph.threads == 0 ? "Auto" : "%d");
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	hint("How many threads work on one simulation step, the one that runs the game "
	     "included. Auto leaves about half the cores to streaming, rendering and "
	     "audio, with at most four Jolt workers. 1 simulates on the game thread "
	     "alone. The result of the simulation is the same whatever the number; "
	     "only the time a step takes changes. The environment variable "
	     "HE_PHYSICS_THREADS overrides this.");
	ImGui::Spacing();

	ImGui::SeparatorText("Time budget");
	Row::sliderFloat("Physics budget##physbudget", &ph.budgetMs, 0.0f, 16.0f,
	                 ph.budgetMs <= 0.0f ? "Off" : "%.1f ms");
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	hint("How many milliseconds one simulation step may spend on the work around "
	     "the physics engine: character updates, scene queries and the bodies of "
	     "streamed cells. What does not fit waits for the next step; a crowd of "
	     "characters is stepped over several steps, each with the time it missed. "
	     "Off applies no limit. The first 32 characters are always stepped. "
	     "Shown in the Performance Profiler. The environment variable "
	     "HE_PHYSICS_BUDGET_MS overrides this.");
	ImGui::Spacing();

	ImGui::SeparatorText("Gravity");
	float g[3] = { ph.gravity.x, ph.gravity.y, ph.gravity.z };
	if (Row::dragFloat3("Gravity##gravity", g, 0.01f, -1000.0f, 1000.0f, "%.2f"))
		ph.gravity = glm::vec3(g[0], g[1], g[2]);
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	hint("Metres per second squared, for rigid bodies. A character controller "
	                    "falls by its own component's gravity, on purpose.");
	if (EditorWidgets::button("Earth"))
	{
		ph.gravity = glm::vec3(0.0f, -9.81f, 0.0f);
		commit = true;
	}
	EditorWidgets::helpForLabel("Earth");
	ImGui::Spacing();

	ImGui::SeparatorText("Large worlds");
	Row::dragFloat("Floating origin radius##floatorigin", &ph.floatingOriginRadius, 100.0f,
	               0.0f, HE::ProjectPhysicsSettings::kMaxFloatingOriginRadius, "%.0f m");
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	hint("0 is off. Above 0, the exported game moves the whole world back under "
	     "the camera once it is this far from the origin, so positions stay "
	     "precise in worlds tens of kilometres across. Scripts that keep "
	     "positions of their own jump by the shift.");

	if (commit)
	{
		commitSettings(ctx, p, "physics settings");
		// And into the running preview, the way the collision matrix goes: a
		// gravity edited during Play should show where it can be seen. The rate
		// needs no push — the step reads it from the project every frame.
		if (ctx.applyPhysicsSettings) ctx.applyPhysicsSettings();
	}
}

// ─── Game ▸ Anti-Cheat ───────────────────────────────────────────────────────
// What the host refuses to believe from a client, and what it does about it
// (docs/anti-cheat-plan.md §4.4). Default-constructed is OFF, which is the
// host exactly as it was before the service existed; the other numbers are the
// plan's starting values and matter only once the switch is on.
//
// Four blocks: the switch and the integrity check, the limits the detectors
// run with, the policy per level, and the game's own value rules. The policy
// is a small grid — one row per level, one column per response — rather than
// six loose checkboxes, because "what happens on Confirmed" is a row you read
// across. Log has no box: it is not optional (§5.2).
void drawAntiCheatPage(AppContext& ctx)
{
	HE::Ed::Help::Scope helpScope("Anti-Cheat");
	ProjectData* pp = openProject(ctx);
	if (!pp) return;
	ProjectData& p = *pp;
	using AC = HE::ProjectAntiCheatSettings;
	AC& a = p.settings.antiCheat;

	settingsFileHint("Read by the host of a session when it starts — the editor's Play as "
	                 "host and the exported build alike. Switched off, the host behaves "
	                 "exactly as it always has.");

	bool commit = false;

	// ── Switch ───────────────────────────────────────────────────────────────
	ImGui::SeparatorText("Detection");
	commit |= EditorWidgets::checkbox("Enable anti-cheat##acenabled", &a.enabled);
	hint("The host scores what each client sends — input rate, a stretched clock, "
	     "moves faster than the entity can go — and acts on the policy below. "
	     "Clients only ever send input either way; this decides whether refusals "
	     "are counted or merely dropped.");
	commit |= EditorWidgets::checkbox("Check client integrity at join##acintegrity", &a.integrityCheck);
	hint("A joining client sends the hashes of its program and paks; the host "
	     "compares them with its own. Catches an edited script or asset, not a "
	     "patched executable.");
	ImGui::Spacing();

	// ── Limits ───────────────────────────────────────────────────────────────
	ImGui::SeparatorText("Limits");
	Row::dragFloat("Clock tolerance##actolerance", &a.tolerance, 0.005f, 0.0f, AC::kMaxTolerance, "%.2f");
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	Row::dragFloat("Clock window##acwindow", &a.windowSec, 0.1f, AC::kMinWindowSec, AC::kMaxWindowSec, "%.1f s");
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	hint("How much faster than real time a client's simulated time may run before "
	     "it counts, and the span it is measured over. The window has to be "
	     "seconds: after a network stall a burst of commands arrives at once "
	     "whose time adds up to exactly what the host waited.");
	Row::dragInt("Max inputs per second##acinputs", &a.maxInputsPerSecond, 1.0f,
	             AC::kMinInputsPerSecond, AC::kMaxInputsPerSecond);
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	Row::dragFloat("Score half-life##achalflife", &a.scoreHalfLifeSec, 0.5f,
	               AC::kMinHalfLifeSec, AC::kMaxHalfLifeSec, "%.1f s");
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	Row::dragFloat("Suspect at##acsuspect", &a.scoreSuspect, 0.1f, 0.0f, AC::kMaxScoreThreshold, "%.1f");
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	Row::dragFloat("Confirmed at##acconfirmed", &a.scoreConfirmed, 0.1f, 0.0f, AC::kMaxScoreThreshold, "%.1f");
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	hint("Every observation adds its weight to a score that halves over the "
	     "half-life; the two thresholds are the levels. Confirmed is kept at or "
	     "above Suspect.");
	ImGui::Spacing();

	// ── Policy ───────────────────────────────────────────────────────────────
	ImGui::SeparatorText("Policy");
	hint("What the host does by itself when a connection reaches a level. A "
	     "script handler for OnCheatDetected may replace it per report. Log is "
	     "always on; a row with nothing else ticked is observation mode, the "
	     "recommended way to start.");
	{
		struct LevelRow { const char* label; std::uint32_t* mask; };
		LevelRow rows[] = { { "Suspect",   &a.policySuspect },
		                    { "Confirmed", &a.policyConfirmed },
		                    { "Hard",      &a.policyHard } };
		// Columns after the level name, in bit order after Log.
		struct Column { const char* head; AC::Response bit; const char* key; };
		const Column cols[] = {
			{ "Event",     AC::Event,     "Anti-Cheat/Policy Event" },
			{ "Telemetry", AC::Telemetry, "Anti-Cheat/Policy Telemetry" },
			{ "Flag",      AC::Flag,      "Anti-Cheat/Policy Flag" },
			{ "Kick",      AC::Kick,      "Anti-Cheat/Policy Kick" },
			{ "Ban",       AC::Ban,       "Anti-Cheat/Policy Ban" },
		};
		constexpr int kCols = IM_ARRAYSIZE(cols);
		if (ImGui::BeginTable("##acpolicy", kCols + 1,
		                      ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg))
		{
			ImGui::TableSetupColumn("##level", ImGuiTableColumnFlags_WidthFixed);
			for (const Column& c : cols)
				ImGui::TableSetupColumn(c.head, ImGuiTableColumnFlags_WidthFixed);
			ImGui::TableHeadersRow();
			for (int r = 0; r < IM_ARRAYSIZE(rows); ++r)
			{
				ImGui::PushID(r);
				ImGui::TableNextRow();
				ImGui::TableSetColumnIndex(0);
				ImGui::AlignTextToFramePadding();
				ImGui::TextUnformatted(rows[r].label);
				for (int c = 0; c < kCols; ++c)
				{
					ImGui::TableSetColumnIndex(c + 1);
					ImGui::PushID(c);
					bool on = (*rows[r].mask & cols[c].bit) != 0;
					if (ImGui::Checkbox("##cell", &on))
					{
						if (on) *rows[r].mask |= cols[c].bit;
						else    *rows[r].mask &= ~static_cast<std::uint32_t>(cols[c].bit);
						commit = true;
					}
					// By key: the box has no label of its own, the column head
					// and the row name are what the user reads.
					EditorWidgets::helpForKey(cols[c].key);
					ImGui::PopID();
				}
				ImGui::PopID();
			}
			ImGui::EndTable();
		}
	}
	Row::inputText("Telemetry URL##actelemetry", &a.telemetryUrl);
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	hint("Where reports are sent when a policy says Telemetry. Empty means no "
	     "telemetry at all. This is the engine's own setting, not the scripts' "
	     "Network permission.");
	ImGui::Spacing();

	// ── Rules ────────────────────────────────────────────────────────────────
	ImGui::SeparatorText("Rules");
	hint("Values the engine cannot know — damage, loot, currency — declared once "
	     "here and checked with one call: anticheat.check(\"Damage\", value, "
	     "player). Range per value, sum per second per player, and what a "
	     "violation counts as.");
	if (a.rules.empty())
		ImGui::TextDisabled("No rules yet. The engine's own checks run without any.");
	int removeAt = -1;
	if (!a.rules.empty()
	    && ImGui::BeginTable("##acrules", 6,
	                         ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg))
	{
		const float num = ImGui::CalcTextSize("00000000").x + ImGui::GetStyle().FramePadding.x * 2.0f;
		ImGui::TableSetupColumn("Name",       ImGuiTableColumnFlags_WidthStretch);
		ImGui::TableSetupColumn("Min",        ImGuiTableColumnFlags_WidthFixed, num);
		ImGui::TableSetupColumn("Max",        ImGuiTableColumnFlags_WidthFixed, num);
		ImGui::TableSetupColumn("Per second", ImGuiTableColumnFlags_WidthFixed, num);
		ImGui::TableSetupColumn("Level",      ImGuiTableColumnFlags_WidthFixed,
		                        ImGui::CalcTextSize("Confirmed").x + ImGui::GetFrameHeight() + 8.0f);
		ImGui::TableSetupColumn("##remove",   ImGuiTableColumnFlags_WidthFixed);
		ImGui::TableHeadersRow();
		for (int i = 0; i < static_cast<int>(a.rules.size()); ++i)
		{
			HE::ProjectAntiCheatRule& rule = a.rules[static_cast<std::size_t>(i)];
			ImGui::PushID(i);
			ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(0);
			ImGui::SetNextItemWidth(-FLT_MIN);
			ImGui::InputTextWithHint("##name", "Damage", &rule.name);
			EditorWidgets::helpForKey("Anti-Cheat/Rule Name");
			commit |= ImGui::IsItemDeactivatedAfterEdit();
			ImGui::TableSetColumnIndex(1);
			ImGui::SetNextItemWidth(-FLT_MIN);
			ImGui::DragFloat("##min", &rule.min, 1.0f, -AC::kMaxRuleValue, AC::kMaxRuleValue, "%g");
			EditorWidgets::helpForKey("Anti-Cheat/Rule Min");
			commit |= ImGui::IsItemDeactivatedAfterEdit();
			ImGui::TableSetColumnIndex(2);
			ImGui::SetNextItemWidth(-FLT_MIN);
			ImGui::DragFloat("##max", &rule.max, 1.0f, -AC::kMaxRuleValue, AC::kMaxRuleValue, "%g");
			EditorWidgets::helpForKey("Anti-Cheat/Rule Max");
			commit |= ImGui::IsItemDeactivatedAfterEdit();
			ImGui::TableSetColumnIndex(3);
			ImGui::SetNextItemWidth(-FLT_MIN);
			ImGui::DragFloat("##persec", &rule.maxPerSecond, 1.0f, 0.0f, AC::kMaxRuleValue, "%g");
			EditorWidgets::helpForKey("Anti-Cheat/Rule Per second");
			commit |= ImGui::IsItemDeactivatedAfterEdit();
			ImGui::TableSetColumnIndex(4);
			ImGui::SetNextItemWidth(-FLT_MIN);
			{
				static const char* const kLevelLabels[] = { "Suspect", "Confirmed", "Hard" };
				static_assert(IM_ARRAYSIZE(kLevelLabels) == HE::kAntiCheatLevelCount);
				int lvl = rule.levelIndex();
				if (ImGui::Combo("##level", &lvl, kLevelLabels, IM_ARRAYSIZE(kLevelLabels)))
				{
					rule.level = HE::kAntiCheatLevels[lvl];
					commit = true;
				}
				EditorWidgets::helpForKey("Anti-Cheat/Rule Level");
			}
			ImGui::TableSetColumnIndex(5);
			if (EditorWidgets::removeButton("\xc3\x97##removerule")) removeAt = i;
			EditorWidgets::helpForKey("Anti-Cheat/Remove rule");
			ImGui::PopID();
		}
		ImGui::EndTable();
	}
	if (removeAt >= 0)
	{
		a.rules.erase(a.rules.begin() + removeAt);
		commit = true;
	}
	if (static_cast<int>(a.rules.size()) < AC::kMaxRules)
	{
		if (EditorWidgets::button("Add Rule"))
		{
			a.rules.push_back(HE::ProjectAntiCheatRule{});
			commit = true;
		}
	}

	if (commit) commitSettings(ctx, p, "anti-cheat settings");
}

// ─── Game ▸ Multiplayer ──────────────────────────────────────────────────────
// What a session of this project IS (docs/gameplay-replication-plan.md §8.4):
// the port it opens, how many players fit, how often the world is sent, and the
// bounds prediction works within. Three blocks, in the order somebody sets them
// up: Session (where and for whom), Replication (how much and how often),
// Discovery (how it is found).
//
// Default-constructed is today's behaviour, so a project that never opens this
// page hosts exactly as it did before the page existed. Every number reaches
// NetGameSession::setProjectDefaults, which is where the editor's Play as Host,
// a packaged game's --host and the net.host row all begin — except the three
// marked below, which are stored and saved but have nothing reading them yet.
// Saying so on the row is the point: a switch that quietly does nothing is
// worse than no switch.
void drawMultiplayerPage(AppContext& ctx)
{
	HE::Ed::Help::Scope helpScope("Multiplayer");
	ProjectData* pp = openProject(ctx);
	if (!pp) return;
	ProjectData& p = *pp;
	using MP = HE::ProjectMultiplayerSettings;
	MP& m = p.settings.multiplayer;

	settingsFileHint("Read when a session starts — Play as Host in the editor, a packaged "
	                 "game's --host or --join, and the net.host row in a script. A session "
	                 "already running keeps the numbers it began with.");

	bool commit = false;

	// ── Session ──────────────────────────────────────────────────────────────
	ImGui::SeparatorText("Session");
	Row::dragInt("Default port##mpport", &m.defaultPort, 1.0f, 0, MP::kMaxPort);
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	hint("The port a host opens when nothing else names one. 47824 sits right "
	     "next to the discovery port, so one firewall rule covers both. 0 lets "
	     "the system pick a free one, which is what two instances on the same "
	     "machine need.");
	Row::sliderInt("Max players##mpmax", &m.maxPlayers, MP::kMinPlayers, MP::kMaxPlayers);
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	hint("Counting the host. Somebody joining a full session is refused with a "
	     "reason, not dropped.");
	Row::dragFloat("Connection timeout##mptimeout", &m.timeoutSec, 0.1f,
	               MP::kMinTimeoutSec, MP::kMaxTimeoutSec, "%.1f s");
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	hint("How long a peer may go completely silent before it counts as gone. "
	     "Short makes a brief network hiccup look like a disconnect; long "
	     "leaves the others waiting for somebody whose cable is out.");
	ImGui::Spacing();

	// ── Replication ──────────────────────────────────────────────────────────
	ImGui::SeparatorText("Replication");
	Row::dragFloat("Tick rate##mptick", &m.tickHz, 1.0f, MP::kMinTickHz, MP::kMaxTickHz, "%.0f Hz");
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	hint("How many times a second the host sends the state of the entities with "
	     "Replication switched on. Bandwidth grows with it in a straight line; "
	     "much below 20 and the smoothing between snapshots starts to show.");
	Row::dragFloat("World extent##mpextent", &m.worldExtent, 16.0f,
	               MP::kMinWorldExtent, MP::kMaxWorldExtent, "%.0f m");
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	hint("Half the width of the area positions are packed for, in metres from "
	     "the origin. Anything outside it is clamped on the way over the wire, "
	     "so it has to contain the playable area comfortably. Larger costs "
	     "precision, not bytes.");
	Row::dragFloat("Interpolation delay##mpinterp", &m.interpolationDelaySec, 0.005f,
	               0.0f, MP::kMaxInterpolationSec, "%.3f s");
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	hint("How far in the past a client draws the other players, so it always "
	     "has two snapshots to move between. This is what makes remote players "
	     "glide instead of jump; it is also exactly how far behind they are.");
	Row::dragFloat("Correction snap distance##mpsnap", &m.reconcileSnapDistance, 0.1f,
	               0.0f, MP::kMaxSnapDistance, "%.2f m");
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	hint("A client moves its own character immediately and the host confirms it "
	     "a moment later. Disagreement further than this is snapped straight to "
	     "the host's answer, because easing away a large error looks like "
	     "sliding on ice.");
	Row::dragFloat("Correction smoothing##mpsmooth", &m.reconcileSmoothing, 0.5f,
	               0.0f, MP::kMaxSmoothing, "%.1f /s");
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	hint("And how quickly a small disagreement is eased away, as a fraction per "
	     "second. Higher is more accurate and more visible; 0 leaves the error "
	     "standing until the next one replaces it.");
	Row::dragInt("Max pending inputs##mppending", &m.maxPendingInputs, 1.0f,
	             MP::kMinPendingInputs, MP::kMaxPendingInputs);
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	hint("How many unconfirmed movements a client keeps so it can replay them "
	     "against a correction. At 60 frames a second, 64 is about a second of "
	     "round trip; beyond that the connection is the problem, not the "
	     "buffer.");
	ImGui::Spacing();

	// ── Discovery ────────────────────────────────────────────────────────────
	ImGui::SeparatorText("Discovery");
	commit |= EditorWidgets::checkbox("Announce on the local network##mplan", &m.discoverLan);
	hint("The host says it is there on the local network, so a second instance "
	     "finds it without anybody typing an address. Only the session's name, "
	     "project and port travel; the join code never does.");
	commit |= EditorWidgets::checkbox("Register with the session directory##mpdir", &m.discoverDirectory);
	hint("For a session over the internet, where the local network cannot help. "
	     "Stored, but nothing reads it yet: the directory is wired up in a "
	     "later step, and until then a session is found on the local network or "
	     "by its address.");
	commit |= EditorWidgets::checkbox("Ask the router to open the port##mpmap", &m.portMapping);
	hint("Automatic port forwarding (UPnP, NAT-PMP, PCP) so players outside the "
	     "local network can reach the host. Stored, but nothing reads it yet — "
	     "same later step as the directory above.");
	// Edited as text, committed when the field is left — a half-typed address
	// written to disk on every keystroke would be a file nobody meant.
	Row::inputText("Relay server (host:port)##mprelay", &m.relayAddress);
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	if (!m.relayAddress.empty())
	{
		HE::Net::RelayAddress parsed;
		std::string why;
		if (!HE::Net::parseRelayAddress(m.relayAddress, parsed, &why))
			ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "Not usable: %s", why.c_str());
	}
	hint("Empty: the host opens a UDP port and players connect to it directly, "
	     "as always. With a relay server, nobody opens a port: the host "
	     "registers the session on the relay and players connect out to it, "
	     "finding the session by the join code alone (the address and port of "
	     "the Join dialog are then not used). The session then runs over TCP "
	     "through the relay, so it is a little later under packet loss than "
	     "direct UDP. Everyone needs the same relay. The relay only passes "
	     "encrypted bytes along. Port 7777 if none is given.");
	Row::dragInt("Max remote calls per second##mprpc", &m.rpcPerSecond, 1.0f,
	             MP::kMinRpcPerSecond, MP::kMaxRpcPerSecond);
	commit |= ImGui::IsItemDeactivatedAfterEdit();
	hint("What one client may ask the host to run per second before the excess "
	     "counts as suspicious. Stored, but nothing reads it yet: calling "
	     "functions across the wire arrives in a later step.");

	if (commit) commitSettings(ctx, p, "multiplayer settings");
}

// ─── Audio ▸ Buses ───────────────────────────────────────────────────────────
// The mixer itself: bus faders, EQ and the spatial-audio backend. The buses and
// the backend choice belong to the project (saved in its .heproj, carried into
// the build you export), so this is where they live.
void drawAudioBusesPage(AppContext& ctx)
{
	HE::Ed::Help::Scope helpScope("Audio Buses");
	AudioMixerPanel::DrawAudioMixer(ctx);
}

} // namespace

// ─── Page table ──────────────────────────────────────────────────────────────

const char* pageTitle(Page page)
{
	switch (page)
	{
	case Page::General:         return "General";
	case Page::Application:     return "Application";
	case Page::RenderDefaults:  return "Game Window";
	case Page::Fonts:           return "Fonts";
	case Page::Permissions:     return "Permissions";
	case Page::Quality:         return "Quality";
	case Page::Shadows:         return "Shadows";
	case Page::VirtualTexture:  return "Virtual Texture";
	case Page::Simulation:      return "Simulation";
	case Page::CollisionLayers: return "Collision Layers";
	case Page::AudioBuses:      return "Audio Buses";
	case Page::AntiCheat:       return "Anti-Cheat";
	case Page::Multiplayer:     return "Multiplayer";
	}
	return "";
}

void drawPage(AppContext& ctx, Page page)
{
	// Names in a column on the left, as in the Details panel: a stacked label
	// over every field doubled the height of each page.
	EditorWidgets::Row::InlineLabels labelColumn;
	switch (page)
	{
	case Page::General:         drawGeneralPage(ctx);         break;
	case Page::Application:     drawApplicationPage(ctx);     break;
	case Page::RenderDefaults:  drawRenderDefaultsPage(ctx);  break;
	case Page::Fonts:           drawFontsPage(ctx);           break;
	case Page::Permissions:     drawPermissionsPage(ctx);     break;
	case Page::Quality:         drawQualityPage(ctx);         break;
	case Page::Shadows:         drawShadowsPage(ctx);         break;
	case Page::VirtualTexture:  drawVirtualTexturePage(ctx);  break;
	case Page::Simulation:      drawSimulationPage(ctx);      break;
	case Page::CollisionLayers: drawCollisionLayersPage(ctx); break;
	case Page::AudioBuses:      drawAudioBusesPage(ctx);      break;
	case Page::AntiCheat:       drawAntiCheatPage(ctx);       break;
	case Page::Multiplayer:     drawMultiplayerPage(ctx);     break;
	}
}

// ─── Preferences ▸ Graphics ──────────────────────────────────────────────────
// One set of rows. With no project open they are the editor's own values. With
// one open, the checkbox at the top says whose they are: the editor's (what the
// viewport previews with and an export ships when the project says nothing) or
// the project's (they go into the build, and the viewport previews with them).
// The widgets are the catalogue's own, bound to a scratch copy of the config
// that starts as the project's values; whatever the edit changed is captured
// back into the block and written through when no control is being dragged any
// more.
void drawGraphics(AppContext& ctx, const char* const* keys, int keyCount)
{
	EditorSettingsPanel::DrawOptions o;
	o.rows     = keys;
	o.rowCount = keyCount;

	ProjectData* pp = (ctx.projectManager && !ctx.projectManager->currentProject().path.empty())
		? &ctx.projectManager->currentProject() : nullptr;
	if (!pp)
	{
		hint("Your own graphics values: what the viewport shows. A project can set "
		     "its own once one is open.");
		ImGui::Spacing();
		EditorSettingsPanel::DrawEngineSettings(ctx, EditorSettingsPanel::SettingsMode::Preferences, o);
		return;
	}
	ProjectData& p = *pp;
	HE::ProjectGraphics& g = p.settings.graphics;

	bool commit = false;
	{
		HE::Ed::Help::Scope helpScope("Project Graphics");
		bool on = g.enabled;
		if (EditorWidgets::checkbox("This project sets its own graphics", &on))
		{
			// Switching on starts from what the editor shows now, so nothing jumps.
			if (on) EditorGraphics::capture(ctx.editorConfig, g);
			g.enabled = on;
			commit = true;
		}
		hint("Off, these are your own values: the viewport shows them and an exported "
		     "build ships the graphics of whoever exports it.\n"
		     "On, they are the project's answer, saved in Config/ProjectSettings.json: "
		     "they go into the build and the viewport previews with them.");
	}
	ImGui::Spacing();

	if (!g.enabled)
	{
		if (commit) commitSettings(ctx, p, "graphics settings");
		EditorSettingsPanel::DrawEngineSettings(ctx, EditorSettingsPanel::SettingsMode::Preferences, o);
		return;
	}

	EditorConfig scratch = ctx.editorConfig;
	EditorGraphics::apply(g, scratch);
	const EditorConfig before = scratch;

	o.config = &scratch;
	EditorSettingsPanel::DrawEngineSettings(ctx, EditorSettingsPanel::SettingsMode::Project, o);

	static bool s_dirty = false;
	if (!EditorGraphics::same(before, scratch))
	{
		EditorGraphics::capture(scratch, g);
		s_dirty = true;
	}
	// A drag changes the block every frame; the file is written once, when the
	// hand lets go.
	if (s_dirty && !ImGui::IsAnyItemActive())
	{
		s_dirty = false;
		commit = true;
	}
	if (commit) commitSettings(ctx, p, "graphics settings");
}

// ─── Preferences ▸ Input: gamepad ────────────────────────────────────────────
// The deadzones the game uses, bound like the graphics rows: the editor's own
// until the project sets its own, which play mode and the export then use.
void drawGamepad(AppContext& ctx)
{
	static const char* const kRows[] = { "gamepad" };
	EditorSettingsPanel::DrawOptions o;
	o.rows     = kRows;
	o.rowCount = 1;

	ProjectData* pp = (ctx.projectManager && !ctx.projectManager->currentProject().path.empty())
		? &ctx.projectManager->currentProject() : nullptr;
	if (!pp)
	{
		EditorSettingsPanel::DrawEngineSettings(ctx, EditorSettingsPanel::SettingsMode::Preferences, o);
		return;
	}
	ProjectData& p = *pp;
	HE::ProjectInputSettings& in = p.settings.input;

	bool commit = false;
	{
		HE::Ed::Help::Scope helpScope("Input");
		if (EditorWidgets::checkbox("This project sets its own deadzones", &in.enabled))
		{
			if (in.enabled)
			{
				in.stickDeadzone   = ctx.editorConfig.GamepadStickDeadzone;
				in.triggerDeadzone = ctx.editorConfig.GamepadTriggerDeadzone;
			}
			commit = true;
		}
		hint("Off, the game uses the deadzones of the machine it runs on: these values "
		     "in the editor, the defaults in an exported build.\n"
		     "On, the rows below are the project's: play mode and the exported game "
		     "both use them, so what you tuned is what ships.");
	}
	ImGui::Spacing();

	if (!in.enabled)
	{
		if (commit) commitSettings(ctx, p, "input settings");
		EditorSettingsPanel::DrawEngineSettings(ctx, EditorSettingsPanel::SettingsMode::Preferences, o);
		return;
	}

	EditorConfig scratch = ctx.editorConfig;
	scratch.GamepadStickDeadzone   = in.stickDeadzone;
	scratch.GamepadTriggerDeadzone = in.triggerDeadzone;
	const float stickBefore   = scratch.GamepadStickDeadzone;
	const float triggerBefore = scratch.GamepadTriggerDeadzone;

	o.config = &scratch;
	EditorSettingsPanel::DrawEngineSettings(ctx, EditorSettingsPanel::SettingsMode::Project, o);

	static bool s_dirty = false;
	if (scratch.GamepadStickDeadzone != stickBefore || scratch.GamepadTriggerDeadzone != triggerBefore)
	{
		in.stickDeadzone   = scratch.GamepadStickDeadzone;
		in.triggerDeadzone = scratch.GamepadTriggerDeadzone;
		s_dirty = true;
	}
	if (s_dirty && !ImGui::IsAnyItemActive())
	{
		s_dirty = false;
		commit = true;
	}
	if (commit) commitSettings(ctx, p, "input settings");
}
#endif // HE_IMGUI_ENABLED

} // namespace ProjectSettingsPanel
