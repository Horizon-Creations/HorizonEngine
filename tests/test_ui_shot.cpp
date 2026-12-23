#include "doctest.h"

#include "ImGuiSoftwareRaster.h"

#include "DocsLibrary.h"
#include "DocsPanel.h"
#include "EditorHelp.h"
#include "EditorTheme.h"
#include "EditorWidgets.h"
#include "HcEditorUtil.h"
#include "HcGraphHost.h"
#include "HcNodeReference.h"
#include "HcGraphHost.h"
#include "GraphEditor.h"   // the canvas under test: node draw order vs on-node widgets
#include "EditorReference.h"
#include "MeshMaterialSlots.h"   // the mesh tabs' slot list, over an in-memory mesh
#include "SequencerTimeline.h"   // the sequencer's strip, over an in-memory clip
#include "CinematicTimeline.h"   // the Cinematic tab's strip, over an in-memory sequence
#include "UITimelineMath.h"
#include "AudioWaveformView.h"    // the Audio Editor's canvas, over synthetic PCM
#include "AudioMixView.h"         // …and its bus dropdown and EQ graph
#include "PanelSpotlight.h"      // the tour card's step-aside, over a real dock layout
#include "TutorialSteps.h"       // …and the curriculum steps it is tested with
#include "GitHubSignInView.h"    // the device-flow dialog's body
#include "ConsoleView.h"         // the console's buffer and rows
#include <filesystem>
#include "HardwarePage.h"         // Preferences » Preview » Hardware

#include <ContentManager/ContentManager.h>
#include <Diagnostics/Log.h>
#include <Diagnostics/HardwareInfo.h>
#include <HorizonCode/HorizonCode.h>
#include <HorizonScene/EngineApi.h>
#include <Types/TypeRegistry.h>

#include <imgui.h>
#include <imgui_internal.h>      // DockBuilder*, FindWindowByName

#include <cfloat>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// ── Editor UI, rendered without a GPU ────────────────────────────────────────
// The headless tests could already DRIVE ImGui — a context and a display size
// are enough — but not see what came out, so anything visual ended at "somebody
// will have to look at it". This closes that: ImGui's output is a triangle list,
// ImGuiSoftwareRaster turns it into pixels, and a scene here is a small ImGui
// tree drawn into an image that can be asserted on and, with HE_UI_DUMP_DIR set,
// written to a file and looked at.
//
//     HE_UI_DUMP_DIR=/tmp/ui ./he_tests -tc="ui shot*"
//     scripts/he_uishot.py /tmp/ui          # → PNGs
//
// The assertions here are deliberately coarse — "the panel drew something",
// "the tooltip added ink where there was none" — because the point of the
// harness is not to pin every pixel. A pixel-exact expectation would fail on
// the next font change and teach everyone to regenerate it unread. What it does
// catch is the class of bug that has no other witness at all: a panel that draws
// nothing, a tooltip that never appears, a theme that leaves text invisible
// against its own background.

using namespace HE::Ed;

namespace
{
	// Where EditorDeps sits in the source tree, for the editor's real font. The
	// scenes are worth little in the default proggy font: half of what they show
	// is spacing and line height, and those are the font's.
	const char* depsDir()
	{
#ifdef HE_EDITOR_DEPS_DIR
		return HE_EDITOR_DEPS_DIR;
#else
		return "";
#endif
	}

	// A headless ImGui context carrying the editor's own look, so a scene is a
	// picture of the editor rather than of default ImGui.
	struct Harness
	{
		Harness(int w, int h)
		{
			ImGui::CreateContext();
			ImGuiIO& io = ImGui::GetIO();
			io.DisplaySize = ImVec2(float(w), float(h));
			io.DeltaTime   = 1.0f / 60.0f;
			io.IniFilename = nullptr;
			io.LogFilename = nullptr;
			// The renderer here IS the one that owns textures — it honours the
			// atlas requests in ImDrawData::Textures.
			io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
			// And it reads ImDrawCmd::VtxOffset, which a scene big enough to pass
			// 64k vertices depends on: without this flag ImGui keeps writing
			// 16-bit indices into one buffer and they wrap, which rasterises as
			// long diagonal smears of text — how this was found. The editor's own
			// backends all set it, so only the harness was ever wrong.
			io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;

			const std::string font = std::string(depsDir()) + "/Fonts/Roboto_Condensed-Bold.ttf";
			ImFontConfig cfg;
			cfg.OversampleH = 2;
			cfg.OversampleV = 2;
			// AddFontFromFileTTF asserts on a missing file in debug builds, so ask
			// first: a checkout without EditorDeps still runs the test, in the
			// default font.
			if (std::FILE* f = std::fopen(font.c_str(), "rb"))
			{
				std::fclose(f);
				body       = io.Fonts->AddFontFromFileTTF(font.c_str(), 15.0f, &cfg);
				subheading = io.Fonts->AddFontFromFileTTF(font.c_str(), 18.0f, &cfg);
				heading    = io.Fonts->AddFontFromFileTTF(font.c_str(), 26.0f, &cfg);
				io.FontDefault = body;
			}
			applyHorizonDarkTheme();
		}
		~Harness() { ImGui::DestroyContext(); }

		ImFont* body       = nullptr;
		ImFont* subheading = nullptr;
		ImFont* heading    = nullptr;
	};

	// Run `body` for `frames` frames and rasterise the last one. More than one
	// frame because almost nothing in ImGui is right on the first: a window has
	// no size until it has been laid out once, and anything that depends on a
	// hover delay needs the clock to run.
	template <typename F>
	he_ui::Image shoot(const char* name, int w, int h, int frames, F&& body)
	{
		he_ui::Image img;
		for (int i = 0; i < frames; ++i)
		{
			ImGui::NewFrame();
			body(i);
			ImGui::Render();
			if (i == frames - 1)
				img = he_ui::rasterize(ImGui::GetDrawData(), w, h);
		}

		// Dumping is opt-in: a test suite that writes files on every run is a
		// test suite people stop running.
		if (const char* dir = std::getenv("HE_UI_DUMP_DIR"); dir && *dir)
			he_ui::writeBmp(img, std::string(dir) + "/" + name + ".bmp");
		return img;
	}

	// The editor's window background, which is what "no ink" means in a shot.
	constexpr std::uint8_t kBgR = 20, kBgG = 18, kBgB = 15;

	// What the documentation reader needs, filled from the harness. The renderer
	// stays null — there is no GPU here, and the panel has to cope with that
	// anyway: it draws on the Project Hub, before one exists.
	DocsPanel::Host hostOf(const Harness& h)
	{
		DocsPanel::Host host;
		host.fontBody       = h.body;
		host.fontSubheading = h.subheading;
		host.fontHeading    = h.heading;
		host.fontCode       = h.body;   // no separate mono face in the harness
		return host;
	}
} // namespace

// ── Documentation figures ────────────────────────────────────────────────────
// Scenes whose name starts with "doc-" are not just for looking at: they are the
// manual's own illustrations. scripts/he_uishot.py --docs converts them into
// EditorDeps/Docs/img, where the reader loads its figures from, and the bundle
// generator places them on the sections named in its FIGURES table.
//
// They are drawn rather than screenshotted from a running editor because a
// picture of where something IS should not also be a picture of somebody's
// project, their panel widths and whatever scene they had open. A labelled map
// of the layout answers "where do I find this" and stays true when the editor's
// contents change.
namespace
{
	// The editor's dock layout as a map, with one panel picked out. `highlight`
	// names the panel to pick out ("" = label them all evenly, which is the
	// figure for the layout section itself).
	void drawLayoutMap(const Harness& h, const char* highlight)
	{
		const ImGuiViewport* vp = ImGui::GetMainViewport();
		ImGui::SetNextWindowPos(vp->Pos);
		ImGui::SetNextWindowSize(vp->Size);
		ImGui::Begin("##layoutmap", nullptr,
		             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
		             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
		             ImGuiWindowFlags_NoSavedSettings);

		ImDrawList* dl = ImGui::GetWindowDrawList();
		const ImVec2 o = vp->Pos, s = vp->Size;

		struct Box { const char* name; float x, y, w, h; };
		// Proportions of the editor's default layout: menu and toolbar strips
		// across the top, the outliner left, details right, content browser
		// along the bottom, the viewport in the middle, the footer under it.
		const float menuH = 0.055f, toolH = 0.075f, footH = 0.055f;
		const float leftW = 0.20f,  rightW = 0.24f, contentH = 0.26f;
		const float midY  = menuH + toolH;
		const float midH  = 1.0f - midY - footH;
		const Box boxes[] = {
			{ "Menu Bar",        0.0f,            0.0f,  1.0f,                    menuH },
			{ "Toolbar",         0.0f,            menuH, 1.0f,                    toolH },
			{ "World Outliner",  0.0f,            midY,  leftW,                   midH - contentH },
			{ "Quick Settings",  0.0f,            midY + midH - contentH, leftW,  contentH },
			{ "Scene",           leftW,           midY,  1.0f - leftW - rightW,   midH - contentH },
			{ "Content Browser", leftW,           midY + midH - contentH,
			                     1.0f - leftW - rightW, contentH },
			{ "Details",         1.0f - rightW,   midY,  rightW,                  midH },
			{ "Footer",          0.0f,            1.0f - footH, 1.0f,             footH },
		};

		for (const Box& b : boxes)
		{
			const ImVec2 p0(o.x + b.x * s.x + 3.0f, o.y + b.y * s.y + 3.0f);
			const ImVec2 p1(o.x + (b.x + b.w) * s.x - 3.0f, o.y + (b.y + b.h) * s.y - 3.0f);
			const bool on = highlight && *highlight && std::strcmp(highlight, b.name) == 0;
			const bool dim = highlight && *highlight && !on;

			dl->AddRectFilled(p0, p1, ImGui::GetColorU32(on ? Theme::warm(0.18f)
			                                                : Theme::warm(0.105f)), 5.0f);
			dl->AddRect(p0, p1, ImGui::GetColorU32(on ? Theme::Accent : Theme::warm(0.22f)),
			            5.0f, 0, on ? 2.5f : 1.0f);

			if (h.subheading && on) ImGui::PushFont(h.subheading, 0.0f);
			const ImVec2 t = ImGui::CalcTextSize(b.name);
			dl->AddText(ImVec2((p0.x + p1.x - t.x) * 0.5f, (p0.y + p1.y - t.y) * 0.5f),
			            ImGui::GetColorU32(on ? Theme::TextHeading
			                                  : dim ? Theme::TextDim : Theme::Text),
			            b.name);
			if (h.subheading && on) ImGui::PopFont();
		}
		ImGui::End();
	}
} // namespace

TEST_CASE("ui shot: the documentation's own figures")
{
	constexpr int W = 900, H = 560;

	struct Fig { const char* name; const char* highlight; };
	const Fig figures[] = {
		{ "doc-layout",          ""                },
		{ "doc-layout-outliner", "World Outliner"  },
		{ "doc-layout-details",  "Details"         },
		{ "doc-layout-content",  "Content Browser" },
		{ "doc-layout-scene",    "Scene"           },
	};
	for (const Fig& f : figures)
	{
		Harness harness(W, H);
		const he_ui::Image img =
			shoot(f.name, W, H, 3, [&](int) { drawLayoutMap(harness, f.highlight); });
		REQUIRE(img.valid());
		CHECK(img.inkedPixels(kBgR, kBgG, kBgB) > 20000);
	}

	// The node tooltip, as the manual's illustration of what hovering gives you.
	{
		constexpr int TW = 620, TH = 300;
		Harness harness(TW, TH);
		HorizonCode::Node node;
		node.type   = HorizonCode::NodeType::EngineCall;
		node.s      = "Physics.Body.addImpulse";
		node.hasArg = true;
		if (const HE::impl::ApiFn* fn = HE::impl::find(node.s))
		{
			for (const auto& p : fn->params)  node.params.push_back({ p.name, p.type, p.isArray });
			for (const auto& r : fn->results) node.results.push_back({ r.name, r.type, r.isArray });
		}
		const he_ui::Image img = shoot("doc-node-tooltip", TW, TH, 3, [&](int) {
			ImGui::SetNextWindowPos(ImVec2(12.0f, 12.0f));
			ImGui::SetNextWindowSize(ImVec2(TW - 24.0f, TH - 24.0f));
			ImGui::Begin("##nodedoc", nullptr,
			             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
			             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
			{
				EditorWidgets::WrapText wrap(ImGui::GetFontSize() * 32.0f);
				HcEditorUtil::drawNodeDoc(node);
			}
			ImGui::End();
		});
		REQUIRE(img.valid());
		CHECK(img.inkedPixels(kBgR, kBgG, kBgB) > 6000);
	}
}

TEST_CASE("ui shot: a Details-style panel draws its rows")
{
	constexpr int W = 420, H = 340;
	Harness harness(W, H);

	float metallic = 0.2f, roughness = 0.6f;
	float color[3] = { 0.8f, 0.5f, 0.2f };
	bool  shadows = true;

	auto scene = [&](int) {
		ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f));
		ImGui::SetNextWindowSize(ImVec2(W - 20.0f, H - 20.0f));
		ImGui::Begin("Details", nullptr,
		             ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
		             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse);
		{
			Help::Scope scope("Material");
			ImGui::CollapsingHeader("Material", ImGuiTreeNodeFlags_DefaultOpen);
			EditorWidgets::Row::sliderFloat("Metallic", &metallic, 0.0f, 1.0f);
			EditorWidgets::Row::sliderFloat("Roughness", &roughness, 0.0f, 1.0f);
			EditorWidgets::Row::colorEdit3("Base Color", color);
			EditorWidgets::checkbox("Casts Shadow", &shadows);
			EditorWidgets::hint("Whether this mesh appears in the shadow maps.");
		}
		ImGui::End();
		EditorWidgets::drawQueuedHelp();
	};

	const he_ui::Image img = shoot("details-panel", W, H, 4, scene);
	REQUIRE(img.valid());

	// A panel that draws nothing still "passes" every layout assertion in the
	// suite — this is the check that does not.
	const int ink = img.inkedPixels(kBgR, kBgG, kBgB);
	INFO("inked pixels: " << ink);
	CHECK(ink > 4000);

	// Inside the panel, and nowhere else: the margin around it must stay the
	// clear colour, which catches a window that escaped its own rectangle.
	std::uint8_t r, g, b, a;
	img.pixel(2, 2, r, g, b, a);
	CHECK(int(r) == int(kBgR));
	CHECK(int(g) == int(kBgG));
	CHECK(int(b) == int(kBgB));
}

TEST_CASE("ui shot: the Hardware page lists the machine, a dash where it cannot tell")
{
	// A made-up but representative machine, installed through the provider seam: the page must show
	// exactly what the module holds, and a dash for every field nothing filled in.
	struct Fake final : HE::HardwareProvider
	{
		HE::HardwareInfo detect() override
		{
			HE::HardwareInfo h;
			h.cpuName = "Example CPU 16-Core Processor"; h.cpuCores = 16; h.cpuThreads = 32; h.cpuArch = "x64";
			h.ramTotalMB = 31859; h.platform = "Windows"; h.osName = "Windows 11";
			h.osVersion = "Windows 11 (10.0 build 26300)"; h.hasBattery = false;
			return h;
		}
		uint64_t freeMemoryMB() override { return 18432; }
		bool     onBattery() override    { return false; }
	};
	struct Restore { ~Restore() { HE::setHardwareProvider(nullptr); } } restore;
	HE::setHardwareProvider(std::make_shared<Fake>());

	// Before the renderer and the window system hand anything over: dashes.
	{
		const auto rows = HardwarePage::rows();
		auto find = [&](const char* group, const char* label) -> std::string {
			for (const auto& r : rows) if (r.group == group && r.label == label) return r.value;
			return "<missing>";
		};
		CHECK(find("Processor", "Name") == "Example CPU 16-Core Processor");
		CHECK(find("Processor", "Cores") == "16");
		CHECK(find("Memory", "Installed") == "31859 MB (31.1 GB)");
		CHECK(find("Memory", "Free now") == "18432 MB (18.0 GB)");
		CHECK(find("Graphics", "Name") == "-");
		CHECK(find("Graphics", "Video memory") == "-");
		CHECK(find("Display", "Resolution") == "-");
		CHECK(find("System", "Battery") == "none");
	}

	HE::GpuInfo gpu;
	gpu.name = "Example GPU 12 GB"; gpu.vendor = "Example"; gpu.driver = "621.01"; gpu.api = "D3D12"; gpu.vramMB = 12010;
	HE::setGpuInfo(gpu);
	HE::DisplayInfo disp;
	disp.width = 2560; disp.height = 1440; disp.refreshHz = 59.94f; disp.scale = 1.25f; disp.name = "Example Monitor";
	HE::setDisplayInfo(disp);
	{
		const auto rows = HardwarePage::rows();
		auto find = [&](const char* group, const char* label) -> std::string {
			for (const auto& r : rows) if (r.group == group && r.label == label) return r.value;
			return "<missing>";
		};
		CHECK(find("Graphics", "Name") == "Example GPU 12 GB");
		CHECK(find("Graphics", "Driver") == "621.01");
		CHECK(find("Graphics", "Video memory") == "12010 MB (11.7 GB)");
		CHECK(find("Graphics", "Graphics API") == "D3D12");
		CHECK(find("Display", "Resolution") == "2560 x 1440 @ 60 Hz");
		CHECK(find("Display", "Interface scale") == "125 %");
	}

	constexpr int W = 560, H = 760;
	Harness harness(W, H);
	auto scene = [&](int) {
		ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f));
		ImGui::SetNextWindowSize(ImVec2(W - 20.0f, H - 20.0f));
		ImGui::Begin("Preferences", nullptr,
		             ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
		             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse);
		HardwarePage::draw();
		ImGui::End();
		EditorWidgets::drawQueuedHelp();
	};
	const he_ui::Image img = shoot("hardware-page", W, H, 4, scene);
	REQUIRE(img.valid());
	const int ink = img.inkedPixels(kBgR, kBgG, kBgB);
	INFO("inked pixels: " << ink);
	CHECK(ink > 6000);
}

TEST_CASE("ui shot: the Hardware page lists every card and display and offers the graphics-card choice")
{
	struct Fake final : HE::HardwareProvider
	{
		static HE::GpuInfo card(const char* name, uint32_t v, uint32_t d, uint64_t mb, const char* drv, bool sw)
		{
			HE::GpuInfo g; g.name = name; g.vendorId = v; g.deviceId = d; g.vramMB = mb; g.driver = drv; g.software = sw;
			g.vendor = HE::gpuVendorFromPciId(v); g.id = HE::makeGpuId(v, d, 0);
			return g;
		}
		HE::HardwareInfo detect() override
		{
			HE::HardwareInfo h;
			h.cpuName = "Example CPU 16-Core Processor"; h.cpuCores = 16; h.cpuThreads = 32; h.cpuArch = "x64";
			h.ramTotalMB = 31859; h.platform = "Windows"; h.osVersion = "Windows 11 (10.0 build 26300)";
			h.gpus = { card("Example Integrated Graphics", 0x1002, 0x13c0, 512, "32.0.21034.41", false),
			           card("Example GPU 12 GB", 0x10de, 0x2786, 12010, "621.01", false),
			           card("Example Software Adapter", 0x1414, 0x008c, 0, "10.0", true) };
			return h;
		}
		uint64_t freeMemoryMB() override { return 18432; }
		bool     onBattery() override    { return false; }
	};
	struct Restore
	{
		std::filesystem::path dir;
		~Restore()
		{
			HE::setGpuChoiceDirectory("");
			HE::setPreferredGpuId("");
			HE::setHardwareProvider(nullptr);
			std::filesystem::remove_all(dir);
		}
	} restore;
	restore.dir = std::filesystem::temp_directory_path() / "he_ui_gpu_choice";
	std::filesystem::remove_all(restore.dir);
	std::filesystem::create_directories(restore.dir);
	HE::setGpuChoiceDirectory(restore.dir.string());
	HE::setHardwareProvider(std::make_shared<Fake>());

	HE::GpuInfo active; active.name = "Example GPU 12 GB"; active.vendorId = 0x10de; active.deviceId = 0x2786; active.api = "D3D12";
	active.vramMB = 12010; active.driver = "621.01";
	HE::setGpuInfo(active);
	HE::setPreferredGpuId("");                          // this run started on the default card
	std::vector<HE::DisplayInfo> displays(2);
	displays[0].id = 1; displays[0].name = "Example Monitor"; displays[0].width = 2560; displays[0].height = 1440;
	displays[0].refreshHz = 60.0f; displays[0].scale = 1.25f; displays[0].primary = true;
	displays[1].id = 2; displays[1].name = "Example Side Monitor"; displays[1].x = 2560; displays[1].width = 1920; displays[1].height = 1080;
	displays[1].refreshHz = 144.0f; displays[1].scale = 1.0f;
	HE::setDisplays(displays, 1);                       // the window is on the second one

	{
		const auto rows = HardwarePage::rows();
		int cards = 0, shown = 0;
		bool inUse = false, current = false;
		for (const auto& r : rows)
		{
			if (r.group == "Graphics cards") { ++cards; inUse = inUse || r.label.find("(in use)") != std::string::npos; }
			if (r.group == "Displays")       { ++shown; current = current || r.value.find("current") != std::string::npos; }
		}
		CHECK(cards == 3);
		CHECK(inUse);
		CHECK(shown == 2);
		CHECK(current);
	}

	// Nothing chosen: the default entry, and every card as an option.
	{
		const HardwarePage::GpuChoice c = HardwarePage::gpuChoice();
		REQUIRE(c.options.size() == 4);
		CHECK(c.options[0].id.empty());
		CHECK(c.options[0].label == "Default (system)");
		CHECK(c.selected == 0);
		CHECK(c.canChoose);
		CHECK(c.options[2].label == "Example GPU 12 GB (12010 MB) - in use");
		CHECK(c.options[3].label.find("(software)") != std::string::npos);
		CHECK(c.note.empty());
	}
	// A card chosen: selected, and the page says it applies at the next start.
	REQUIRE(HE::savePreferredGpu("1002:13c0:0"));
	{
		const HardwarePage::GpuChoice c = HardwarePage::gpuChoice();
		CHECK(c.selected == 1);
		CHECK(c.note.find("next time") != std::string::npos);
	}
	// The choice this run started with: no "next start" note any more.
	HE::setPreferredGpuId("1002:13c0:0");
	CHECK(HardwarePage::gpuChoice().note.empty());
	// A card that is not in the machine: its own entry, selected, and a sentence about the fallback.
	REQUIRE(HE::savePreferredGpu("dead:beef:0"));
	{
		const HardwarePage::GpuChoice c = HardwarePage::gpuChoice();
		REQUIRE(c.options.size() == 5);
		CHECK(c.selected == 4);
		CHECK(c.options[4].label == "dead:beef:0 (not present)");
		CHECK(c.note.find("not in this machine") != std::string::npos);
	}
	// A backend that cannot choose says so instead.
	REQUIRE(HE::savePreferredGpu("1002:13c0:0"));
	{
		HE::GpuSelection sel; sel.canChoose = false; sel.honored = false; sel.requested = "1002:13c0:0";
		sel.note = "OpenGL cannot choose the graphics card";
		HE::setGpuSelection(sel);
		const HardwarePage::GpuChoice c = HardwarePage::gpuChoice();
		CHECK_FALSE(c.canChoose);
		CHECK(c.note.find("OpenGL cannot choose") != std::string::npos);
		HE::setPreferredGpuId("");                      // this run started on the default card: the note shows
	}

	constexpr int W = 560, H = 1080;
	Harness harness(W, H);
	auto scene = [&](int) {
		ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f));
		ImGui::SetNextWindowSize(ImVec2(W - 20.0f, H - 20.0f));
		ImGui::Begin("Preferences", nullptr,
		             ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
		             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse);
		HardwarePage::draw();
		ImGui::End();
		EditorWidgets::drawQueuedHelp();
	};
	const he_ui::Image img = shoot("hardware-page-multi", W, H, 4, scene);
	REQUIRE(img.valid());
	const int ink = img.inkedPixels(kBgR, kBgG, kBgB);
	INFO("inked pixels: " << ink);
	CHECK(ink > 8000);
}

TEST_CASE("ui shot: several entities selected, the rows they disagree on say so")
{
	constexpr int W = 420, H = 380;
	Harness harness(W, H);

	float position[3] = { 1.0f, 4.5f, -2.0f };
	float intensity   = 3.0f;
	float range       = 10.0f;
	float color[3]    = { 1.0f, 0.9f, 0.7f };
	int   type        = 1;
	bool  shadows     = true;
	const char* kTypes[] = { "Directional", "Point", "Spot" };

	auto scene = [&](int) {
		ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f));
		ImGui::SetNextWindowSize(ImVec2(W - 20.0f, H - 20.0f));
		ImGui::Begin("Details", nullptr,
		             ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
		             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse);
		{
			// What the multi-selection panel sets up from EditorMultiEdit::rowMarks:
			// Position differs in Y only; intensity, colour, type and the shadow
			// switch differ as a whole; range is shared.
			const EditorWidgets::Row::MixedScope mixed(
				{ { "position", 0b010u }, { "intensity", ~0u }, { "color", ~0u },
				  { "type", ~0u }, { "castsShadow", ~0u } });
			ImGui::CollapsingHeader("Light", ImGuiTreeNodeFlags_DefaultOpen);
			EditorWidgets::Row::dragFloat3("Position", position, 0.05f);
			EditorWidgets::Row::combo("Type", &type, kTypes, 3);
			EditorWidgets::Row::colorEdit3("Color", color);
			EditorWidgets::Row::dragFloat("Intensity", &intensity, 0.05f);
			EditorWidgets::Row::dragFloat("Range", &range, 0.1f);
			EditorWidgets::checkbox("Casts Shadow##light", &shadows);
		}
		EditorWidgets::hint("Differs across the selection: Position (Y), Type, Color, "
		                    "Intensity, Casts Shadow");
		ImGui::End();
	};

	const he_ui::Image img = shoot("details-mixed", W, H, 4, scene);
	REQUIRE(img.valid());
	const int ink = img.inkedPixels(kBgR, kBgG, kBgB);
	INFO("inked pixels: " << ink);
	CHECK(ink > 4000);
	// The values underneath are untouched by drawing them as mixed.
	CHECK(position[1] == doctest::Approx(4.5f));
	CHECK(type == 1);
	CHECK(shadows);
}

TEST_CASE("ui shot: hovering a row raises its help tooltip")
{
	constexpr int W = 520, H = 320;
	Harness harness(W, H);
	ImGuiIO& io = ImGui::GetIO();

	float mass = 70.0f;
	ImVec2 rowCenter{ -1.0f, -1.0f };

	auto scene = [&](int) {
		ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f));
		ImGui::SetNextWindowSize(ImVec2(240.0f, 160.0f));
		ImGui::Begin("Details", nullptr,
		             ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
		             ImGuiWindowFlags_NoSavedSettings);
		{
			Help::Scope scope("Rigid Body");
			EditorWidgets::Row::dragFloat("Mass", &mass, 0.5f);
			const ImVec2 mn = ImGui::GetItemRectMin();
			const ImVec2 mx = ImGui::GetItemRectMax();
			rowCenter = ImVec2((mn.x + mx.x) * 0.5f, (mn.y + mx.y) * 0.5f);
		}
		ImGui::End();
		EditorWidgets::drawQueuedHelp();
	};

	// Pointer away: the baseline.
	io.AddMousePosEvent(float(W) - 4.0f, float(H) - 4.0f);
	const he_ui::Image plain = shoot("row-plain", W, H, 4, scene);
	const int plainInk = plain.inkedPixels(kBgR, kBgG, kBgB);

	// Pointer on the row, held there long enough for ImGui to consider a tooltip
	// owed (it wants the mouse stationary first — see EditorWidgets.h).
	REQUIRE(rowCenter.x > 0.0f);
	io.AddMousePosEvent(rowCenter.x, rowCenter.y);
	const he_ui::Image hovered = shoot("row-tooltip", W, H, 40, scene);
	const int hoveredInk = hovered.inkedPixels(kBgR, kBgG, kBgB);

	// The tooltip is a whole extra window of text: it cannot fail to add ink.
	INFO("plain=" << plainInk << " hovered=" << hoveredInk);
	CHECK(hoveredInk > plainInk + 1500);

	// And it is drawn OUTSIDE the little panel — below and right of the cursor,
	// in the area the panel does not cover. That is the part a "did anything
	// change" count alone would not distinguish from a hover highlight.
	int inkRight = 0;
	for (int y = 0; y < H; ++y)
		for (int x = 270; x < W; ++x)
		{
			std::uint8_t r, g, b, a;
			hovered.pixel(x, y, r, g, b, a);
			if (std::abs(int(r) - int(kBgR)) > 6 || std::abs(int(g) - int(kBgG)) > 6 ||
			    std::abs(int(b) - int(kBgB)) > 6)
				++inkRight;
		}
	INFO("ink right of the panel: " << inkRight);
	CHECK(inkRight > 800);
}

TEST_CASE("ui shot: the theme keeps text legible against its own background")
{
	// The one property a screenshot can check that no layout assertion can: that
	// the editor's own palette does not paint text onto a background of the same
	// value. A theme change that made body text invisible would pass every other
	// test in this suite.
	constexpr int W = 300, H = 120;
	Harness harness(W, H);

	auto scene = [&](int) {
		ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
		ImGui::SetNextWindowSize(ImVec2(float(W), float(H)));
		ImGui::Begin("legibility", nullptr,
		             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
		             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
		ImGui::TextUnformatted("Horizon Engine");
		ImGui::TextDisabled("dimmed second line");
		ImGui::End();
	};

	const he_ui::Image img = shoot("legibility", W, H, 4, scene);
	REQUIRE(img.valid());

	// Walk the two text lines and find the brightest pixel; against the window
	// background it has to be a real contrast, not a shade of it.
	int brightest = 0, darkest = 255;
	for (int y = 0; y < 60; ++y)
		for (int x = 0; x < W; ++x)
		{
			std::uint8_t r, g, b, a;
			img.pixel(x, y, r, g, b, a);
			const int lum = (int(r) * 30 + int(g) * 59 + int(b) * 11) / 100;
			brightest = std::max(brightest, lum);
			darkest   = std::min(darkest, lum);
		}
	INFO("luminance range in the text area: " << darkest << ".." << brightest);
	CHECK(brightest - darkest > 90);
}

// ── The documentation reader, drawn for real ─────────────────────────────────
// Not a stand-in: this is DocsPanel::draw over the bundle that ships, in a
// headless context. It is the only way to see the reader at all — the editor's
// chrome cannot be screenshotted through the engine's own frame dump, which
// renders the SCENE — and it is the check that the page actually lays out:
// paragraphs, a reference table, a code listing and a callout each go through a
// different path in the block renderer, and every one of them can come out empty
// without anything else noticing.
TEST_CASE("ui shot: the HorizonCode guide's hands-on sections are in the manual")
{
	// The walkthrough, the node anatomy and the canvas gestures are what a new
	// author opens first; F1 and the tutorial link to them by these ids.
	constexpr int W = 1000, H = 640;
	Harness harness(W, H);
	const DocsPanel::Host host = hostOf(harness);
	HE::Ed::Docs::Library& lib = HE::Ed::Docs::library();
#ifdef HE_DOCS_BUNDLE_PATH
	REQUIRE(lib.load(HE_DOCS_BUNDLE_PATH));
#endif
	REQUIRE(lib.loaded());
	for (const char* topic : { "horizoncode", "horizoncode#first-graph", "horizoncode#reading-nodes",
	                           "horizoncode#canvas", "horizoncode#recipes", "horizoncode#pitfalls" })
	{
		INFO(topic);
		DocsPanel::openTopic(topic);
		REQUIRE(DocsPanel::isOpen());
		std::string name = std::string("docs-") + topic;
		if (const std::size_t hash = name.find('#'); hash != std::string::npos) name[hash] = '-';
		const he_ui::Image img = shoot(name.c_str(), W, H, 4, [&](int) { DocsPanel::draw(host); });
		REQUIRE(img.valid());
		CHECK(img.inkedPixels(kBgR, kBgG, kBgB) > 100000);
	}
}

TEST_CASE("ui shot: the documentation reader lays a page out")
{
	constexpr int W = 1000, H = 640;
	Harness harness(W, H);
	const DocsPanel::Host host = hostOf(harness);

	// Point the library at the bundle in the source tree. The panel would look
	// beside the running executable, and a test binary does not live where the
	// editor does.
	HE::Ed::Docs::Library& lib = HE::Ed::Docs::library();
#ifdef HE_DOCS_BUNDLE_PATH
	REQUIRE(lib.load(HE_DOCS_BUNDLE_PATH));
#endif
	REQUIRE(lib.loaded());

	// The Editor Manual's layout section: prose, then the panel table, then more
	// prose. If any of the three is missing from the shot, the block renderer
	// dropped it.
	DocsPanel::openTopic("editor#layout");
	REQUIRE(DocsPanel::isOpen());

	const he_ui::Image img = shoot("docs-reader", W, H, 4,
	                               [&](int) { DocsPanel::draw(host); });
	REQUIRE(img.valid());

	const int ink = img.inkedPixels(kBgR, kBgG, kBgB);
	INFO("inked pixels: " << ink);
	CHECK(ink > 100000);

	// The body column, right of the sidebar, must carry text — that is where the
	// page goes, and a reader that renders its navigation and nothing else is
	// exactly the failure this catches.
	int bodyInk = 0;
	for (int y = 90; y < H - 40; ++y)
		for (int x = 300; x < W - 20; ++x)
		{
			std::uint8_t r, g, b, a;
			img.pixel(x, y, r, g, b, a);
			const int lum = (int(r) * 30 + int(g) * 59 + int(b) * 11) / 100;
			if (lum > 90) ++bodyInk;   // text, not panel background
		}
	INFO("bright pixels in the body column: " << bodyInk);
	CHECK(bodyInk > 3000);

	DocsPanel::close();
}

// ── The language switcher ────────────────────────────────────────────────────
// The one block in the reader whose whole point is that a click changes what is
// on screen, which is exactly what no string comparison can answer: "did the
// well draw", "is one segment armed", "did the armed one move when it was
// clicked". The page is synthetic on purpose — this is the widget under test,
// not the manual's wording, and step 3 of this feature is what puts real
// examples into the bundle.
namespace
{
	// The armed segment paints EditorToolbar::kOnBg (168,100,30). Nothing else in
	// this page is that colour: the theme's own amber is 206,124,36 and the gold
	// 234,194,78, both well outside the tolerance.
	struct AmberSpan { int count = 0, minX = 1 << 20, maxX = -1; };

	AmberSpan armedSegment(const he_ui::Image& img, int x0, int x1, int y0, int y1)
	{
		AmberSpan s;
		for (int y = y0; y < y1; ++y)
			for (int x = x0; x < x1; ++x)
			{
				std::uint8_t r, g, b, a;
				img.pixel(x, y, r, g, b, a);
				if (std::abs(int(r) - 168) < 14 && std::abs(int(g) - 100) < 14 &&
				    std::abs(int(b) - 30) < 14)
				{
					++s.count;
					s.minX = std::min(s.minX, x);
					s.maxX = std::max(s.maxX, x);
				}
			}
		return s;
	}

	// A page with one worked example in three languages. The listings differ in
	// length as well as in text, so switching is visible in more than the well.
	HE::Ed::Docs::Page langsPage()
	{
		using namespace HE::Ed::Docs;
		Block langs;
		langs.kind = BlockKind::LangTabs;
		// The language IDS are deliberately not the real ones: the reader keeps
		// one choice for the whole manual in a file-static, and a fixture that
		// answered to "lua" would be armed differently depending on what ran
		// before it. Nothing matches these, so the block always opens on its
		// first variant — which is what makes "the armed cell moved right" a
		// statement about the click. The LABELS stay real, because those are
		// what the help lookup is keyed by.
		langs.vars.push_back({ "fixture-lua", "Lua", "finder.lua",
		                       "local player = scene.find(\"Player\")\n"
		                       "print(player)" });
		langs.vars.push_back({ "fixture-python", "Python", "finder.py",
		                       "player = scene.find(\"Player\")\n"
		                       "print(player)\n"
		                       "print(player.transform)" });
		langs.vars.push_back({ "fixture-cpp", "C++", "Game.cpp",
		                       "auto player = scene.find(\"Player\");" });

		Block lead;
		lead.kind = BlockKind::Lead;
		lead.runs.push_back({ "Every later example needs a handle on something.",
		                      Style::Body, "" });

		Section sec;
		sec.id      = "find";
		sec.title   = "Find an entity";
		sec.eyebrow = "Examples";
		sec.text    = "scene find player";
		sec.blocks.push_back(lead);
		sec.blocks.push_back(langs);

		Page page;
		page.id      = "langswitch";
		page.file    = "langswitch.html";
		page.title   = "Switcher Fixture";
		page.summary = "One task, three languages.";
		page.sections.push_back(sec);
		return page;
	}
} // namespace

TEST_CASE("ui shot: the example switcher arms one language and swaps the listing")
{
	constexpr int W = 1000, H = 640;
	Harness harness(W, H);
	const DocsPanel::Host host = hostOf(harness);

	HE::Ed::Docs::Library& lib = HE::Ed::Docs::library();
#ifdef HE_DOCS_BUNDLE_PATH
	REQUIRE(lib.load(HE_DOCS_BUNDLE_PATH));
#endif
	REQUIRE(lib.loaded());
	// appendPage replaces by id, so running this twice in one binary is the same
	// as running it once.
	lib.appendPage(langsPage());

	DocsPanel::openTopic("langswitch#find");
	REQUIRE(DocsPanel::isOpen());

	const he_ui::Image before = shoot("docs-lang-switcher", W, H, 4,
	                                  [&](int) { DocsPanel::draw(host); });
	REQUIRE(before.valid());

	// The body column, right of the sidebar. Nothing chrome-coloured lives there
	// on this page but the well.
	const AmberSpan first = armedSegment(before, 300, W - 20, 90, H - 40);
	INFO("armed-segment pixels: " << first.count << " x " << first.minX << ".."
	     << first.maxX);
	CHECK(first.count > 200);          // a segment, not a stray pixel
	CHECK(first.maxX > first.minX);

	// Nobody has chosen yet, so the block shows the first language it offers —
	// and the armed cell is therefore the LEFTMOST one. Its neighbour sits just
	// past it, two pixels of gap away.
	const int clickX = first.maxX + 10;
	int armedY = -1;
	for (int y = 90; y < H - 40 && armedY < 0; ++y)
	{
		std::uint8_t r, g, b, a;
		before.pixel(first.minX + 2, y, r, g, b, a);
		if (std::abs(int(r) - 168) < 14 && std::abs(int(g) - 100) < 14 &&
		    std::abs(int(b) - 30) < 14)
			armedY = y + 6;
	}
	REQUIRE(armedY > 0);

	// Press the second segment. ImGui reads its input queue in NewFrame, so an
	// event posted while frame N is being built is acted on in frame N+1 — hence
	// down on one frame, up on the next, and two more frames to settle.
	ImGuiIO& io = ImGui::GetIO();
	const he_ui::Image after = shoot("docs-lang-switcher-clicked", W, H, 6, [&](int i) {
		if (i == 0)
		{
			io.AddMousePosEvent(float(clickX), float(armedY));
			io.AddMouseButtonEvent(0, true);
		}
		if (i == 1) io.AddMouseButtonEvent(0, false);
		// And off the well again, so the shot is not a picture of a hover.
		if (i == 3) io.AddMousePosEvent(float(W) * 0.5f, float(H) - 10.0f);
		DocsPanel::draw(host);
	});
	REQUIRE(after.valid());

	const AmberSpan second = armedSegment(after, 300, W - 20, 90, H - 40);
	INFO("after the click: " << second.count << " x " << second.minX << ".."
	     << second.maxX);
	CHECK(second.count > 200);
	// The armed cell moved to the right — one choice, and the click made it.
	CHECK(second.minX > first.minX);

	DocsPanel::close();
}

TEST_CASE("ui shot: the practical examples, in the manual that ships")
{
	// The one above proves the widget; this one proves the CONTENT. Five tasks,
	// four languages each, converted out of the website — and the shot is the
	// only place the question no assertion answers can be settled: does the
	// well sit in the prose like a part of it, without the band and the hairline
	// that EditorToolbar draws around a real toolbar.
	//
	// It does NOT answer the other one, whether the listings have the glyphs
	// they need: hostOf hands the reader the body font, because the harness has
	// no mono face. That belongs to the bundle and is asked there — see "no
	// listing needs a glyph the CODE font cannot draw" in test_docs_library.
	constexpr int W = 1000, H = 640;
	Harness harness(W, H);
	const DocsPanel::Host host = hostOf(harness);

	HE::Ed::Docs::Library& lib = HE::Ed::Docs::library();
#ifdef HE_DOCS_BUNDLE_PATH
	REQUIRE(lib.load(HE_DOCS_BUNDLE_PATH));
#endif
	REQUIRE(lib.loaded());

	DocsPanel::openTopic("scripting#examples");
	REQUIRE(DocsPanel::isOpen());

	const he_ui::Image img = shoot("docs-examples", W, H, 4,
	                               [&](int) { DocsPanel::draw(host); });
	REQUIRE(img.valid());

	// A well in the body column: the section opens on the first task, so the
	// switcher for it is on screen without scrolling.
	const AmberSpan armed = armedSegment(img, 300, W - 20, 90, H - 40);
	INFO("armed-segment pixels: " << armed.count << " x " << armed.minX << ".."
	     << armed.maxX);
	CHECK(armed.count > 200);

	// And the listing under it. A langs block that lost its variants would still
	// draw the well — the body column has to carry the code as well.
	int bodyInk = 0;
	for (int y = 90; y < H - 40; ++y)
		for (int x = 300; x < W - 20; ++x)
		{
			std::uint8_t r, g, b, a;
			img.pixel(x, y, r, g, b, a);
			const int lum = (int(r) * 30 + int(g) * 59 + int(b) * 11) / 100;
			if (lum > 90) ++bodyInk;
		}
	INFO("bright pixels in the body column: " << bodyInk);
	CHECK(bodyInk > 3000);

	DocsPanel::close();
}

// ── Two notes are two boxes ──────────────────────────────────────────────────
// Found by looking at the shot above, not by an assertion: every callout on a
// page asked ImGui for the child window "##callout", so all of them WERE one
// window. On "Practical Examples" — four notes, one per task — the reader drew a
// single box near the top holding all four, each one pages away from the example
// it explains, and every string assertion about the page stayed green because
// the text was all still there.
//
// The witness is the tone bar: drawCallout paints one 3 px stripe in AccentHi
// down the left edge of each box, so counting separated stripes counts boxes.
TEST_CASE("ui shot: two callouts in one section are two boxes, not one")
{
	using namespace HE::Ed::Docs;
	constexpr int W = 1000, H = 640;
	Harness harness(W, H);
	const DocsPanel::Host host = hostOf(harness);

	HE::Ed::Docs::Library& lib = HE::Ed::Docs::library();
#ifdef HE_DOCS_BUNDLE_PATH
	REQUIRE(lib.load(HE_DOCS_BUNDLE_PATH));
#endif
	REQUIRE(lib.loaded());

	auto note = [](const char* text) {
		Block inner;
		inner.kind = BlockKind::Paragraph;
		inner.runs.push_back({ text, Style::Body, "" });
		Block out;
		out.kind = BlockKind::Callout;
		out.tone = Tone::Note;
		out.blocks.push_back(inner);
		return out;
	};

	Block prose;
	prose.kind = BlockKind::Paragraph;
	prose.runs.push_back({ "Prose between the two, so they cannot merely touch.",
	                       Style::Body, "" });

	Section sec;
	sec.id    = "notes";
	sec.title = "Two Notes";
	sec.text  = "two notes";
	sec.blocks.push_back(note("The first note, about the first thing."));
	sec.blocks.push_back(prose);
	sec.blocks.push_back(note("The second note, about the second thing."));

	Page page;
	page.id      = "calloutfixture";
	page.file    = "calloutfixture.html";
	page.title   = "Callout Fixture";
	page.summary = "Two notes with prose between them.";
	page.sections.push_back(sec);
	lib.appendPage(page);

	DocsPanel::openTopic("calloutfixture#notes");
	REQUIRE(DocsPanel::isOpen());

	const he_ui::Image img = shoot("docs-two-callouts", W, H, 4,
	                               [&](int) { DocsPanel::draw(host); });
	REQUIRE(img.valid());

	// AccentHi through ImGui's float→u8 conversion, which saturates rather than
	// rounding down: (219, 155, 55). Nothing else in the body column is that.
	const ImVec4 t = HE::Ed::Theme::AccentHi;
	const int tr = int(t.x * 255.0f + 0.5f);
	const int tg = int(t.y * 255.0f + 0.5f);
	const int tb = int(t.z * 255.0f + 0.5f);

	// One row per scanline that holds any tone-bar pixel, then the runs of them.
	// A gap of more than four rows is the space between two boxes; anything
	// smaller is the anti-aliasing at a corner.
	// From 260, not the 300 the other scenes use: the stripe sits on the very
	// left edge of the box, a few pixels right of the sidebar, and a body column
	// that starts at 300 walks straight past it.
	int bars = 0, gap = 99;
	for (int y = 90; y < H - 40; ++y)
	{
		bool onBar = false;
		for (int x = 260; x < W - 20 && !onBar; ++x)
		{
			std::uint8_t r, g, b, a;
			img.pixel(x, y, r, g, b, a);
			onBar = std::abs(int(r) - tr) < 12 && std::abs(int(g) - tg) < 12 &&
			        std::abs(int(b) - tb) < 12;
		}
		if (onBar)
		{
			if (gap > 4) ++bars;
			gap = 0;
		}
		else
			++gap;
	}

	INFO("tone bars found in the body column: " << bars);
	CHECK(bars == 2);

	DocsPanel::close();
}

TEST_CASE("ui shot: a node explains itself on hover")
{
	// What a graph author sees when the cursor rests on a node: the call's name,
	// where it comes from, what it does, and its pins — in the same colours and
	// glyphs the canvas draws those pins with. Rendered here because it is the
	// one place the pin vocabulary can actually be checked: "is the exec pin a
	// white triangle" is not a question a string comparison can answer.
	constexpr int W = 560, H = 320;
	Harness harness(W, H);

	HorizonCode::Node node;
	node.type   = HorizonCode::NodeType::EngineCall;
	node.s      = "Physics.Body.addImpulse";
	node.hasArg = true;   // an exec call
	if (const HE::impl::ApiFn* fn = HE::impl::find(node.s))
	{
		for (const auto& p : fn->params)  node.params.push_back({ p.name, p.type, p.isArray });
		for (const auto& r : fn->results) node.results.push_back({ r.name, r.type, r.isArray });
	}

	auto scene = [&](int) {
		ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f));
		ImGui::SetNextWindowSize(ImVec2(W - 20.0f, H - 20.0f));
		ImGui::Begin("node", nullptr,
		             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
		             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
		{
			EditorWidgets::WrapText wrap(ImGui::GetFontSize() * 32.0f);
			HcEditorUtil::drawNodeDoc(node);
		}
		ImGui::End();
	};

	const he_ui::Image img = shoot("node-doc", W, H, 4, scene);
	REQUIRE(img.valid());
	CHECK(img.inkedPixels(kBgR, kBgG, kBgB) > 8000);

	// The pin glyphs are the point: somewhere in the lower half there has to be
	// ink in a pin colour that is neither the background nor the text — the
	// teal of an Int, the mint of a Vec3. A tooltip that lost its dots would
	// still be full of text and pass every other check here.
	int coloured = 0;
	for (int y = H / 2; y < H - 10; ++y)
		for (int x = 10; x < 80; ++x)
		{
			std::uint8_t r, g, b, a;
			img.pixel(x, y, r, g, b, a);
			const int mx = std::max({ int(r), int(g), int(b) });
			const int mn = std::min({ int(r), int(g), int(b) });
			if (mx - mn > 40 && mx > 90) ++coloured;   // saturated = a pin dot
		}
	INFO("saturated pixels in the pin column: " << coloured);
	CHECK(coloured > 20);
}

namespace
{
	// A small but typical HorizonCode graph: an event into an exec engine call
	// into a Branch, pure math with inline editors, a compact getter, a Print
	// with a text box. The nodes every graph is made of, wired, at one zoom.
	struct NodeGraphScene
	{
		HorizonCode::Graph graph;
		GraphEditor::State ge;
		int selected = 0;
		HcGraphHost::Host host;

		int pinOf(int node, const char* label, bool input) const
		{
			const HorizonCode::Node* n = graph.findNode(node);
			for (const auto& p : HcGraphHost::nodePins(*n))
				if (p.input == input && p.label == label) return p.id;
			return -1;
		}

		NodeGraphScene()
		{
			namespace HC = HorizonCode;
			using NT = HC::NodeType;
			const auto add = [&](NT t, float x, float y) {
				return HcGraphHost::addNode(graph, t, ImVec2(x, y), 0); };
			const auto engine = [&](const char* id, float x, float y) {
				const int nid = add(NT::EngineCall, x, y);
				HC::Node* n = graph.findNode(nid);
				n->s = id;
				if (const HE::impl::ApiFn* fn = HE::impl::find(id))
				{
					n->hasArg = fn->isExec;
					for (const auto& p : fn->params)  n->params.push_back({ p.name, p.type, p.isArray });
					for (const auto& r : fn->results) n->results.push_back({ r.name, r.type, r.isArray });
				}
				return nid;
			};
			const int ev  = add(NT::Event, 30, 30);
			graph.findNode(ev)->s = "BeginPlay";
			const int imp = engine("Physics.Body.addImpulse", 260, 30);
			const int br  = add(NT::Branch, 560, 30);
			const int pos = engine("World.Transform.worldPosition", 30, 230);
			const int gt  = add(NT::Greater, 300, 250);
			const int sum = add(NT::Add, 30, 380);
			const int pr  = add(NT::Print, 760, 30);
			const int self = add(NT::GetSelf, 560, 250);
			add(NT::ConstColor, 760, 230);                              // a body node
			engine("Physics.Joint.setCollideConnected", 300, 400);       // long names
			add(NT::ArrayGet, 760, 400);                                // container pins
			add(NT::Not, 560, 330);                                     // one-input operator

			ge.pan  = ImVec2(0.0f, 0.0f);
			ge.zoom = 1.0f;
			host.graph        = &graph;
			host.ge           = &ge;
			host.selectedNode = &selected;
			host.title        = [](const HC::Node& n) { return HcGraphHost::defaultNodeTitle(n); };
			host.onEdit       = [](bool) {};

			GraphEditor::Model m = HcGraphHost::buildModel(host);
			const auto wire = [&](int a, const char* ap, int b, const char* bp) {
				const int o = pinOf(a, ap, false), i = pinOf(b, bp, true);
				if (o >= 0 && i >= 0) m.connect(a, o, b, i);
			};
			const auto wireIdx = [&](int a, int b) {   // first exec out → first exec in
				const auto pa = HcGraphHost::nodePins(*graph.findNode(a));
				const auto pb = HcGraphHost::nodePins(*graph.findNode(b));
				int o = -1, i = -1;
				for (const auto& p : pa) if (!p.input && p.isExec) { o = p.id; break; }
				for (const auto& p : pb) if (p.input && p.isExec) { i = p.id; break; }
				if (o >= 0 && i >= 0) m.connect(a, o, b, i);
			};
			wireIdx(ev, imp);
			wireIdx(imp, br);
			wireIdx(br, pr);
			// Data wires: first data output → a named input. A wired input
			// next to an unwired one is the case the inline editors care about.
			const auto wireData = [&](int a, int b, const char* in) {
				for (const auto& p : HcGraphHost::nodePins(*graph.findNode(a)))
					if (!p.input && !p.isExec) { const int i = pinOf(b, in, true);
						if (i >= 0) m.connect(a, p.id, b, i); return; }
			};
			wireData(sum, gt, "A");
			wireData(gt, br, "Cond");
			wireData(self, imp, "entity");
			(void)pos; (void)wire;
			ge.selected = imp;
		}
	};
}

TEST_CASE("ui shot: the drag-off menu offers own functions and Set for a data wire")
{
	// A Float output and a Float input, each dragged onto empty canvas, in a graph
	// that has a function taking a Float and a Float variable. Both used to be
	// missing from a DATA drag: functions were offered to exec wires only, and Set
	// was never offered off an input although it passes its value on.
	namespace HC = HorizonCode;
	using NT = HC::NodeType;
	constexpr int W = 300, H = 380;
	Harness harness(W, H);

	HC::Graph graph;
	GraphEditor::State ge;
	int selected = 0;
	const int fn = HcGraphHost::addNode(graph, NT::FunctionEntry, ImVec2(0, 0), 0);
	graph.findNode(fn)->s = "Damage";
	graph.findNode(fn)->params = { { "Amount", HC::PinType::Float, false } };
	HC::Variable score; score.name = "Score"; score.type = HC::PinType::Float;
	graph.variables.push_back(score);
	const int lit = HcGraphHost::addNode(graph, NT::ConstFloat, ImVec2(0, 200), 0);
	const int cmp = HcGraphHost::addNode(graph, NT::Greater, ImVec2(300, 200), 0);

	const HcGraphHost::MenuOpts menus{ {}, {},
		{ NT::Event, NT::FunctionEntry, NT::FunctionCall, NT::FunctionReturn,
		  NT::GetVariable, NT::SetVariable, NT::EngineCall }, {} };
	HcGraphHost::Host host;
	host.graph = &graph; host.ge = &ge; host.selectedNode = &selected;
	host.title = [](const HC::Node& n) { return HcGraphHost::defaultNodeTitle(n); };
	host.onEdit = [](bool) {};
	host.menus = &menus;
	GraphEditor::Model m = HcGraphHost::buildModel(host);

	const auto pinOf = [&](int node, bool input) {
		for (const auto& p : HcGraphHost::nodePins(*graph.findNode(node)))
			if (p.input == input && !p.isExec) return p.id;
		return -1;
	};
	const auto menuShot = [&](const char* name, int node, bool input) {
		const std::size_t before = graph.nodes.size();
		const he_ui::Image img = shoot(name, W, H, 3, [&](int) {
			ImGui::SetNextWindowPos(ImVec2(0, 0));
			ImGui::SetNextWindowSize(ImVec2(float(W), float(H)));
			ImGui::Begin("menu", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings);
			// The list's END, where the Functions and Variables sections are.
			ImGui::SetNextWindowScroll(ImVec2(0.0f, 100000.0f));
			m.drawPinDragMenu(node, pinOf(node, input), input, ImVec2(100, 100));
			ImGui::End();
		});
		CHECK(graph.nodes.size() == before);   // drawing the menu creates nothing
		return img;
	};
	CHECK(menuShot("drag-menu-float-out", lit, false).valid());
	CHECK(menuShot("drag-menu-float-in", cmp, true).valid());

	// An element reference (Get Element of a Text) and a variable of a control
	// class: dragging off either lists that class's properties as Get/Set.
	HC::Node el; el.type = NT::GetElement; el.elem = 4; el.s = "Label1"; el.className = "ui:Text";
	const int elem = graph.addNode(el);
	HC::Variable btn; btn.name = "Btn"; btn.type = HC::PinType::Ref; btn.className = "ui:Button";
	graph.variables.push_back(btn);
	const int getBtn = HcGraphHost::addNode(graph, NT::GetVariable, ImVec2(0, 400), 0);
	graph.findNode(getBtn)->s = "Btn";
	graph.findNode(getBtn)->propType = HC::PinType::Ref;
	const auto topShot = [&](const char* name, int node) {
		return shoot(name, W, H, 3, [&](int) {
			ImGui::SetNextWindowPos(ImVec2(0, 0));
			ImGui::SetNextWindowSize(ImVec2(float(W), float(H)));
			ImGui::Begin("menu", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings);
			ImGui::SetNextWindowScroll(ImVec2(0.0f, 0.0f));   // the list's top
			m.drawPinDragMenu(node, pinOf(node, false), false, ImVec2(100, 100));
			ImGui::End();
		});
	};
	CHECK(topShot("drag-menu-element-ref", elem).valid());
	CHECK(topShot("drag-menu-button-var", getBtn).valid());
	// A Create Object without a class: its type is unknown, so every type is
	// offered with its members (here, with no project content: the controls).
	const int co = HcGraphHost::addNode(graph, NT::CreateObject, ImVec2(0, 600), 0);
	CHECK(topShot("drag-menu-untyped-ref", co).valid());
}

// The manual's result pictures: the finished graph of each walkthrough and
// recipe on the HorizonCode page, drawn by the real canvas. Regenerate with
//     HE_UI_DUMP_DIR=<dir> he_tests -tc="ui shot: the guide's result figures"
// and copy hc_result_*.bmp (as PNG) next to Website/HorizonEngineDocs/horizoncode.html.
TEST_CASE("ui shot: the guide's result figures")
{
	namespace HC = HorizonCode;
	using NT = HC::NodeType;
	using PT = HC::PinType;
	struct Fig
	{
		HC::Graph g;
		int node(NT t, float x, float y) { return HcGraphHost::addNode(g, t, ImVec2(x, y), 0); }
		HC::Node& at(int id) { return *g.findNode(id); }
		int execOut(int id, int k = 0) { return HcGraphHost::pinRanges(at(id)).execOut0 + k; }
		int execIn(int id)             { return HcGraphHost::pinRanges(at(id)).execIn0; }
		int dataOut(int id, int k = 0) { return HcGraphHost::pinRanges(at(id)).dataOut0 + k; }
		int dataIn(int id, int k = 0)  { return HcGraphHost::pinRanges(at(id)).dataIn0 + k; }
		void exec(int a, int b, int k = 0) { CHECK(g.connect(a, execOut(a, k), b, execIn(b))); }
		void data(int a, int ak, int b, int bk) { CHECK(g.connect(a, dataOut(a, ak), b, dataIn(b, bk))); }
		int event(const char* name, float x, float y) { const int e = node(NT::Event, x, y); at(e).s = name; return e; }
		int print(const char* text, float x, float y)
		{
			const int p = node(NT::Print, x, y);
			HC::Value v; v.type = PT::String; v.s = text;
			at(p).pinDefaults[0] = v;
			return p;
		}
	};
	const auto render = [&](const char* name, Fig& f, int w, int h) {
		Harness harness(w, h);
		GraphEditor::State ge;
		ge.pan = ImVec2(20.0f, 20.0f);
		int selected = 0;
		HcGraphHost::Host host;
		host.graph = &f.g; host.ge = &ge; host.selectedNode = &selected;
		host.title = [](const HC::Node& n) {
			return n.type == NT::GetElement ? "Get " + n.s : HcGraphHost::defaultNodeTitle(n); };
		host.onEdit = [](bool) {};
		GraphEditor::Model m = HcGraphHost::buildModel(host);
		const he_ui::Image img = shoot(name, w, h, 4, [&](int) {
			ImGui::SetNextWindowPos(ImVec2(0, 0));
			ImGui::SetNextWindowSize(ImVec2(float(w), float(h)));
			ImGui::Begin("graph", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
			             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
			GraphEditor::draw("fig", m, ge, ImGui::GetContentRegionAvail());
			ImGui::End();
		});
		CHECK(img.valid());
	};

	{   // Your First Graph: OnLevelLoaded → Delay 2 s → Print.
		Fig f;
		const int ev = f.event("OnLevelLoaded", 0, 20);
		const int d  = f.node(NT::Delay, 200, 20);
		HC::Value two; two.type = PT::Float; two.f = 2.0f;
		f.at(d).pinDefaults[0] = two;
		const int p  = f.print("Hello from the level", 480, 20);
		f.exec(ev, d); f.exec(d, p);
		render("hc_result_first_graph", f, 800, 170);
	}
	{   // Once when the player walks in: OnBeginOverlap → Do Once → Print.
		Fig f;
		const int ev = f.event("OnBeginOverlap", 0, 20);
		const int o  = f.node(NT::DoOnce, 220, 20);
		const int p  = f.print("The door opens", 400, 20);
		f.exec(ev, o); f.exec(o, p);
		render("hc_result_once", f, 720, 160);
	}
	{   // Two paths: Branch on a Bool variable.
		Fig f;
		HC::Variable v; v.name = "IsOpen"; v.type = PT::Bool;
		f.g.variables.push_back(v);
		const int ev = f.event("BeginPlay", 0, 20);
		const int g  = f.node(NT::GetVariable, 0, 120);
		f.at(g).s = "IsOpen"; f.at(g).propType = PT::Bool;
		const int b  = f.node(NT::Branch, 200, 20);
		const int t  = f.print("It is open", 420, 0);
		const int e  = f.print("It is closed", 420, 110);
		f.exec(ev, b); f.data(g, 0, b, 0);
		f.exec(b, t, 0); f.exec(b, e, 1);
		render("hc_result_branch", f, 700, 210);
	}
	{   // Count something: Set Score = Score + 1.
		Fig f;
		HC::Variable v; v.name = "Score"; v.type = PT::Float;
		f.g.variables.push_back(v);
		const int ev = f.event("OnBeginOverlap", 0, 20);
		const int g  = f.node(NT::GetVariable, 0, 130);
		f.at(g).s = "Score"; f.at(g).propType = PT::Float;
		const int a  = f.node(NT::Add, 170, 120);
		HC::Value one; one.type = PT::Float; one.f = 1.0f;
		f.at(a).pinDefaults[1] = one;
		const int s  = f.node(NT::SetVariable, 360, 20);
		f.at(s).s = "Score"; f.at(s).propType = PT::Float;
		f.exec(ev, s); f.data(g, 0, a, 0); f.data(a, 0, s, 0);
		render("hc_result_count", f, 620, 210);
	}
	{   // A widget element as an object: Construct → Set Text on Label1.
		Fig f;
		const int ev = f.event("Construct", 0, 20);
		HC::Node el; el.type = NT::GetElement; el.elem = 1; el.s = "Label1"; el.className = "ui:Text";
		el.x = 0; el.y = 120;
		const int r = f.g.addNode(el);
		const int st = f.node(NT::SetExternal, 220, 20);
		f.at(st).s = "Text"; f.at(st).propType = PT::String; f.at(st).className = "ui:Text";
		HC::Value hi; hi.type = PT::String; hi.s = "Hello";
		f.at(st).pinDefaults[1] = hi;
		f.exec(ev, st); f.data(r, 0, st, 0);
		render("hc_result_element", f, 560, 190);
	}
}

TEST_CASE("ui shot: a HorizonCode graph's nodes, at three zooms")
{
	constexpr int W = 1100, H = 560;
	Harness harness(W, H);
	NodeGraphScene s;
	const auto shot = [&](const char* name, float zoom) {
		s.ge.zoom = zoom;
		GraphEditor::Model m = HcGraphHost::buildModel(s.host);
		return shoot(name, W, H, 4, [&](int) {
			ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
			ImGui::SetNextWindowSize(ImVec2(float(W), float(H)));
			ImGui::Begin("graph", nullptr,
			             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
			             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
			GraphEditor::draw("hcshot", m, s.ge, ImGui::GetContentRegionAvail());
			ImGui::End();
		});
	};
	const he_ui::Image z1  = shot("node-graph-z100", 1.0f);
	const he_ui::Image z06 = shot("node-graph-z060", 0.6f);
	const he_ui::Image z15 = shot("node-graph-z150", 1.5f);
	REQUIRE(z1.valid());
	CHECK(z1.inkedPixels(kBgR, kBgG, kBgB) > 20000);
	CHECK(z06.valid());
	CHECK(z15.valid());
}

TEST_CASE("ui shot: the generated node reference")
{
	// The page that replaced the website's hand-written node reference: one
	// section per callable thing, with the pins the node really has. Shot
	// because the two things worth checking about it are visual — that the
	// three hundred sections do not read as a wall, and that the pin colours
	// made it onto the page.
	constexpr int W = 1000, H = 640;
	Harness harness(W, H);
	const DocsPanel::Host host = hostOf(harness);

	HE::Ed::Docs::Library& lib = HE::Ed::Docs::library();
#ifdef HE_DOCS_BUNDLE_PATH
	REQUIRE(lib.load(HE_DOCS_BUNDLE_PATH));
#endif
	HE::Ed::NodeReference::install(lib);

	DocsPanel::openTopic("horizoncode-nodes#Physics.Body.addImpulse");
	const he_ui::Image img = shoot("node-reference", W, H, 4,
	                               [&](int) { DocsPanel::draw(host); });
	REQUIRE(img.valid());
	CHECK(img.inkedPixels(kBgR, kBgG, kBgB) > 80000);

	// A generated sky row: the biggest family on the page, and the one a reader
	// is most likely to land on first. One input or one output and nothing else,
	// which is the narrowest a node preview ever gets.
	DocsPanel::openTopic("horizoncode-nodes#World.Environment.cycleSeconds");
	const he_ui::Image env = shoot("node-reference-env", W, H, 4,
	                               [&](int) { DocsPanel::draw(host); });
	REQUIRE(env.valid());
	CHECK(env.inkedPixels(kBgR, kBgG, kBgB) > 60000);

	// A built-in as well: those have exec pins on both sides and headers in a
	// different colour family, so they are where a preview drawn from one
	// example would come apart.
	DocsPanel::openTopic("horizoncode-nodes#node.Branch");
	const he_ui::Image builtin = shoot("node-reference-builtin", W, H, 4,
	                                   [&](int) { DocsPanel::draw(host); });
	REQUIRE(builtin.valid());
	CHECK(builtin.inkedPixels(kBgR, kBgG, kBgB) > 60000);
	DocsPanel::close();
}

TEST_CASE("docs reader: the sidebar's groups belong to the user once it has landed")
{
	// The node reference's sidebar folds its three hundred sections into their
	// categories, and the group holding the section just opened unfolds itself.
	// Doing that EVERY frame is the bug: the user's click flips the group and
	// the next frame sets it straight back, so no group can be opened by hand.
	//
	// This is the window in which the sidebar may still override — it has to
	// close, and it has to be open long enough to survive the frames a
	// navigation takes to settle.
	Harness harness(400, 300);
	const DocsPanel::Host host = hostOf(harness);
	HE::Ed::Docs::Library& lib = HE::Ed::Docs::library();
#ifdef HE_DOCS_BUNDLE_PATH
	REQUIRE(lib.load(HE_DOCS_BUNDLE_PATH));
#endif
	HE::Ed::NodeReference::install(lib);

	DocsPanel::openTopic("horizoncode-nodes#Physics.Body.addImpulse");
	CHECK(DocsPanel::navigatingGroups());

	int frames = 0;
	for (; frames < 20 && DocsPanel::navigatingGroups(); ++frames)
	{
		ImGui::NewFrame();
		DocsPanel::draw(host);
		ImGui::Render();
		ImGui::EndFrame();
	}
	CHECK_FALSE(DocsPanel::navigatingGroups());
	// Long enough to survive a navigation settling, short enough that the very
	// next thing the user does is theirs.
	INFO("frames the sidebar kept control: " << frames);
	CHECK(frames >= 2);
	CHECK(frames <= 6);
	DocsPanel::close();
}

TEST_CASE("docs reader: an F1 that was already answered is not toggled back shut")
{
	// The interaction this whole feature exists for: F1 over a node opens the
	// manual at that node's entry. Two handlers meet in one frame — the graph
	// canvas consumes F1 inline while drawing, and the editor has a global F1
	// that toggles the reader at the end of the frame. Without the guard, the
	// second undoes the first and the key appears to do nothing.
	Harness harness(400, 300);
	HE::Ed::Docs::Library& lib = HE::Ed::Docs::library();
#ifdef HE_DOCS_BUNDLE_PATH
	REQUIRE(lib.load(HE_DOCS_BUNDLE_PATH));
#endif
	HE::Ed::NodeReference::install(lib);
	DocsPanel::close();

	ImGui::NewFrame();
	CHECK_FALSE(DocsPanel::openedThisFrame());
	DocsPanel::openTopic("horizoncode-nodes#Physics.Body.addImpulse");
	CHECK(DocsPanel::isOpen());
	// Within the same frame the editor's F1 block must stand down.
	CHECK(DocsPanel::openedThisFrame());
	ImGui::Render();
	ImGui::EndFrame();

	// And on the NEXT frame the toggle is free again, or F1 could never close
	// the reader at all.
	ImGui::NewFrame();
	CHECK_FALSE(DocsPanel::openedThisFrame());
	ImGui::Render();
	ImGui::EndFrame();
	DocsPanel::close();
}

TEST_CASE("ui shot: the generated editor reference")
{
	// The manual's new middle: one entry per control, generated from the same
	// table the hover tooltips come from, so F1 on a slider opens the slider.
	constexpr int W = 1000, H = 640;
	Harness harness(W, H);
	const DocsPanel::Host host = hostOf(harness);

	HE::Ed::Docs::Library& lib = HE::Ed::Docs::library();
#ifdef HE_DOCS_BUNDLE_PATH
	REQUIRE(lib.load(HE_DOCS_BUNDLE_PATH));
#endif
	HE::Ed::NodeReference::install(lib);
	HE::Ed::EditorReference::install(lib);

	// Exactly where F1 on the Bloom Threshold slider now lands — the entry for
	// that slider, not a chapter about post-processing. The settings page is the
	// one worth shooting: its groups are the Preferences window's own categories,
	// read out of the catalog's row() calls, so a category renamed there and not
	// here shows up in this picture.
	//
	// Asserted rather than assumed: openTopic on an anchor that does not exist
	// leaves the reader wherever it was, which in a shot looks like a page that
	// simply scrolled somewhere else. That is how a broken anchor hides.
	{
		int pg = -1, sec = -1;
		REQUIRE(lib.resolve("editor-settings#Preferences.Post-Processing.Bloom Threshold", pg, sec));
		REQUIRE(sec >= 0);
	}
	DocsPanel::openTopic("editor-settings#Preferences.Post-Processing.Bloom Threshold");
	const he_ui::Image img = shoot("editor-reference", W, H, 4,
	                               [&](int) { DocsPanel::draw(host); });
	REQUIRE(img.valid());
	CHECK(img.inkedPixels(kBgR, kBgG, kBgB) > 60000);
	DocsPanel::close();
}

TEST_CASE("ui shot: the editor reference explains every new Feedback switch")
{
	// Thema 140 added ten switches to Preferences ▸ Feedback. Each must land on
	// its own entry when F1 is pressed on it, and that entry's "More about this"
	// must reach the chapter it names (editor#preferences, horizoncode#graphs).
	// A key that is spelled differently here than on the panel resolves to
	// nothing, and a shot of it would just show some other part of the page.
	constexpr int W = 1000, H = 640;
	Harness harness(W, H);
	const DocsPanel::Host host = hostOf(harness);

	HE::Ed::Docs::Library& lib = HE::Ed::Docs::library();
#ifdef HE_DOCS_BUNDLE_PATH
	REQUIRE(lib.load(HE_DOCS_BUNDLE_PATH));
#endif
	HE::Ed::NodeReference::install(lib);
	HE::Ed::EditorReference::install(lib);

	static const char* const kNew[] = {
		"Compile Moment", "Commit Moment", "Tutorial Moment", "Problem Pulse",
		"Compile Sound", "Compile Failed Sound", "Commit Sound", "Tutorial Sound",
		"Problem Sound", "Drag and Drop Sound",
	};
	for (const char* label : kNew)
	{
		const std::string key = std::string("Preferences/Feedback/") + label;
		INFO("key: " << key);
		const Help::Entry* e = Help::findKey(key);
		REQUIRE(e != nullptr);
		const std::string topic = Help::referenceTopic(key);
		CHECK(topic == std::string("editor-settings#Preferences.Feedback.") + label);
		int pg = -1, sec = -1;
		CHECK(lib.resolve(topic, pg, sec));
		CHECK(sec >= 0);
		REQUIRE(e->topic != nullptr);
		INFO("concept: " << std::string(e->topic));
		int cpg = -1, csec = -1;
		CHECK(lib.resolve(e->topic, cpg, csec));
		CHECK(csec >= 0);
	}

	// Two pictures: the page sorts by label, so Commit Moment starts a run of
	// five new entries, and Drag and Drop Sound is the one the graphs link to.
	const struct { const char* anchor; const char* name; } shots[] = {
		{ "editor-settings#Preferences.Feedback.Commit Moment", "editor-reference-feedback-commit" },
		{ "editor-settings#Preferences.Feedback.Drag and Drop Sound", "editor-reference-feedback-dragdrop" },
	};
	for (const auto& s : shots)
	{
		DocsPanel::openTopic(s.anchor);
		const he_ui::Image img = shoot(s.name, W, H, 4,
		                               [&](int) { DocsPanel::draw(host); });
		REQUIRE(img.valid());
		CHECK(img.inkedPixels(kBgR, kBgG, kBgB) > 60000);
		DocsPanel::close();
	}
}

TEST_CASE("ui shot: a page of tables and a diagram")
{
	// The rendering page is the reader's hardest case: a wide reference table
	// (Backends), a second one under it, and the frame pipeline as a diagram.
	// All three are the kinds of block that look fine in prose and wrong in a
	// panel, which is why they get a shot of their own.
	constexpr int W = 1000, H = 640;
	Harness harness(W, H);
	const DocsPanel::Host host = hostOf(harness);

	HE::Ed::Docs::Library& lib = HE::Ed::Docs::library();
#ifdef HE_DOCS_BUNDLE_PATH
	REQUIRE(lib.load(HE_DOCS_BUNDLE_PATH));
#endif
	HE::Ed::NodeReference::install(lib);

	DocsPanel::openTopic("rendering#pipeline");
	const he_ui::Image flow = shoot("docs-flow", W, H, 4,
	                                [&](int) { DocsPanel::draw(host); });
	REQUIRE(flow.valid());
	CHECK(flow.inkedPixels(kBgR, kBgG, kBgB) > 60000);

	DocsPanel::openTopic("rendering#backends");
	const he_ui::Image table = shoot("docs-tables", W, H, 4,
	                                 [&](int) { DocsPanel::draw(host); });
	REQUIRE(table.valid());
	CHECK(table.inkedPixels(kBgR, kBgG, kBgB) > 60000);
	DocsPanel::close();
}

TEST_CASE("ui shot: the Quality Settings section of the manual")
{
	// The newest section of the rendering page: a five-column presets table, three
	// sub-headings, a script-rows table and two listings. Taller than the other
	// shots so the table and the first sub-heading are both in frame.
	constexpr int W = 1000, H = 900;
	Harness harness(W, H);
	const DocsPanel::Host host = hostOf(harness);

	HE::Ed::Docs::Library& lib = HE::Ed::Docs::library();
#ifdef HE_DOCS_BUNDLE_PATH
	REQUIRE(lib.load(HE_DOCS_BUNDLE_PATH));
#endif
	HE::Ed::NodeReference::install(lib);

	DocsPanel::openTopic("rendering#quality");
	const he_ui::Image img = shoot("docs-quality", W, H, 4,
	                               [&](int) { DocsPanel::draw(host); });
	REQUIRE(img.valid());
	CHECK(img.inkedPixels(kBgR, kBgG, kBgB) > 60000);
	DocsPanel::close();
}

TEST_CASE("ui shot: searching the manual from the reader")
{
	constexpr int W = 1000, H = 640;
	Harness harness(W, H);
	const DocsPanel::Host host = hostOf(harness);

	HE::Ed::Docs::Library& lib = HE::Ed::Docs::library();
#ifdef HE_DOCS_BUNDLE_PATH
	REQUIRE(lib.load(HE_DOCS_BUNDLE_PATH));
#endif
	REQUIRE(lib.loaded());

	DocsPanel::openSearch("shadow");
	const he_ui::Image img = shoot("docs-search", W, H, 4,
	                               [&](int) { DocsPanel::draw(host); });
	REQUIRE(img.valid());
	CHECK(img.inkedPixels(kBgR, kBgG, kBgB) > 60000);
	DocsPanel::close();
}

// ── On-node controls must not float above the node in front of them ─────────
// Reported as "Steuerelemente auf HC-Nodes rendern immer ganz oben, auch über
// anderen Node-Bodies", and it was structural rather than a z-order slip: the
// inline editors and node bodies were drawn inside ImGui::BeginChild, and
// AddWindowToDrawData (imgui.cpp) appends a window's OWN draw list first and
// every child window after it. Every widget in a child therefore sat above
// every node background on the canvas, whatever the node order was.
//
// This is the measurement, not an argument: two overlapping nodes, the BACK one
// carrying a body widget in a colour nothing else on the canvas uses, and a
// pixel read inside the overlap. Before the fix that pixel was the widget's
// colour. It has to be the front node's body.
TEST_CASE("Graph canvas: a node in front covers the widgets of the node behind it")
{
	constexpr int W = 320, H = 240;
	Harness harness(W, H);

	// A colour no node background, header, border or grid line uses, so a single
	// pixel read is unambiguous about which of the two it came from.
	constexpr ImU32 kLoud = IM_COL32(255, 0, 255, 255);

	GraphEditor::Model m;
	GraphEditor::State st;
	st.pan  = ImVec2(0.0f, 0.0f);
	st.zoom = 1.0f;

	// Node 1 sits back-left and owns the loud body; node 2 is drawn after it and
	// therefore in front, overlapping node 1's body area.
	m.nodeIds = []{ return std::vector<int>{ 1, 2 }; };
	m.getPos  = [](int id, float& x, float& y)
	{ x = (id == 1) ? 40.0f : 90.0f; y = (id == 1) ? 40.0f : 60.0f; };
	m.setPos  = [](int, float, float){};
	m.title   = [](int id){ return id == 1 ? std::string("Back") : std::string("Front"); };
	m.headerColor = [](int){ return IM_COL32(60, 60, 70, 255); };
	m.pins    = [](int){ return std::vector<GraphEditor::Pin>{}; };
	m.links   = []{ return std::vector<std::array<int, 4>>{}; };
	m.connect = [](int, int, int, int){ return false; };
	// BOTH nodes reserve a body, so the front one's box is tall enough to
	// actually lie over the back one's. Only the back one PAINTS into its body —
	// the front one stays its plain background, which is what the sample below
	// expects to find there.
	m.nodeBodyHeight = [](int){ return 60.0f; };
	m.drawNodeBody   = [&](int id, ImVec2 bmin, ImVec2 bmax, float)
	{ if (id == 1) ImGui::GetWindowDrawList()->AddRectFilled(bmin, bmax, kLoud); };

	const he_ui::Image img = shoot("graph-node-overlap", W, H, 3, [&](int)
	{
		ImGui::SetNextWindowPos(ImVec2(0, 0));
		ImGui::SetNextWindowSize(ImVec2((float)W, (float)H));
		ImGui::Begin("##canvas", nullptr,
			ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
			ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
		GraphEditor::draw("##ge", m, st, ImVec2((float)W, (float)H));
		ImGui::End();
	});
	REQUIRE(img.valid());

	auto loudPixels = [&](int x0, int y0, int x1, int y1)
	{
		int n = 0;
		for (int y = y0; y < y1; ++y)
			for (int x = x0; x < x1; ++x)
			{
				std::uint8_t r, g, b, a;
				img.pixel(x, y, r, g, b, a);
				if (r > 200 && g < 60 && b > 200) ++n;
			}
		return n;
	};

	// The body must be drawn at all — otherwise the assertion below would pass
	// for the wrong reason (nothing drawn is also "not on top").
	CHECK(loudPixels(0, 0, W, H) > 0);

	// …and it must be drawn where we think it is, or the sample below could sit
	// beside the overlap and pass while the bug is still there.
	CHECK(loudPixels(60, 80, 90, 120) > 0);

	// The sample: well inside the FRONT node's box, in the region where the two
	// boxes overlap. Graph (90,60) with pan 0 and zoom 1, node width ~177 and a
	// 60-unit body, so this rectangle is inside both nodes. Nothing loud may
	// reach it — that is what "the node in front covers what is behind it" means.
	CHECK(loudPixels(110, 85, 200, 120) == 0);
}

// ── A click picks the node in FRONT ─────────────────────────────────────────
// Reported as "es wird nicht immer die oberste Node ausgewählt beim Klick bzw.
// beim Drag", and the cause was placement rather than maths: selection ran
// INSIDE the node loop and stopped at the first node it hit. The loop draws
// back-to-front, so the first hit is the node at the BOTTOM — in an overlap the
// node behind was selected and dragged, every time.
//
// No pixels needed here, just ImGui's own input path: the harness feeds a mouse
// position and a press, and the canvas is asked who it picked.
TEST_CASE("Graph canvas: clicking an overlap selects the node in front")
{
	constexpr int W = 320, H = 240;
	Harness harness(W, H);

	GraphEditor::Model m;
	GraphEditor::State st;
	st.pan  = ImVec2(0.0f, 0.0f);
	st.zoom = 1.0f;

	// Node 2 is listed second, so it is drawn second — in front of node 1 — and
	// their boxes overlap around screen (98,68)…(225,132).
	m.nodeIds = []{ return std::vector<int>{ 1, 2 }; };
	m.getPos  = [](int id, float& x, float& y)
	{ x = (id == 1) ? 40.0f : 90.0f; y = (id == 1) ? 40.0f : 60.0f; };
	m.setPos  = [](int, float, float){};
	m.title   = [](int id){ return id == 1 ? std::string("Back") : std::string("Front"); };
	m.headerColor = [](int){ return IM_COL32(60, 60, 70, 255); };
	m.pins    = [](int){ return std::vector<GraphEditor::Pin>{}; };
	m.links   = []{ return std::vector<std::array<int, 4>>{}; };
	m.connect = [](int, int, int, int){ return false; };
	m.nodeBodyHeight = [](int){ return 60.0f; };

	ImGuiIO& io = ImGui::GetIO();
	const ImVec2 inOverlap(150.0f, 100.0f);

	auto frame = [&](bool mouseDown)
	{
		io.MousePos = inOverlap;
		io.MouseDown[0] = mouseDown;
		ImGui::NewFrame();
		ImGui::SetNextWindowPos(ImVec2(0, 0));
		ImGui::SetNextWindowSize(ImVec2((float)W, (float)H));
		ImGui::Begin("##canvas", nullptr,
			ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
			ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
		GraphEditor::draw("##ge", m, st, ImVec2((float)W, (float)H));
		ImGui::End();
		ImGui::Render();
	};

	// Two settling frames: ImGui resolves hover from the PREVIOUS frame, so a
	// press on frame one would land on a canvas that does not know it is hovered.
	frame(false);
	frame(false);
	frame(true);          // the press

	CHECK(st.selected == 2);
	// …and the drag that press started must move the same node, or a drag would
	// pick up the one behind while the click highlighted the one in front.
	CHECK(st.dragNode == 2);
}

// ── Grabbing a node brings it to the front ──────────────────────────────────
// Reported as a feel problem, which is the right way to read it: dragging a node
// along BEHIND its neighbours looks like the canvas is fighting you, and the
// grabbed node is the one moment where the reader's attention is on exactly this
// node.
//
// Two halves are checked, because only having both is worth anything. The
// PICTURE has to change in the overlap — a raise nobody can see is not a raise —
// and the HIT TEST has to follow it, or the node would look raised while a click
// in the overlap still picks the other one.
TEST_CASE("Graph canvas: grabbing a node raises it above the one in front")
{
	constexpr int W = 320, H = 240;
	Harness harness(W, H);

	GraphEditor::Model m;
	GraphEditor::State st;
	st.pan  = ImVec2(0.0f, 0.0f);
	st.zoom = 1.0f;

	// Same geometry as the test above: node 2 is listed second, so the graph's
	// own order draws it in front of node 1, and they overlap.
	m.nodeIds = []{ return std::vector<int>{ 1, 2 }; };
	m.getPos  = [](int id, float& x, float& y)
	{ x = (id == 1) ? 40.0f : 90.0f; y = (id == 1) ? 40.0f : 60.0f; };
	m.setPos  = [](int, float, float){};
	m.title   = [](int id){ return id == 1 ? std::string("Back") : std::string("Front"); };
	// Distinct headers, so the two nodes cannot rasterise to the same pixels and
	// make the comparison below pass for the wrong reason.
	m.headerColor = [](int id){ return id == 1 ? IM_COL32(200, 60, 60, 255)
	                                           : IM_COL32(60, 60, 200, 255); };
	m.pins    = [](int){ return std::vector<GraphEditor::Pin>{}; };
	m.links   = []{ return std::vector<std::array<int, 4>>{}; };
	m.connect = [](int, int, int, int){ return false; };
	m.nodeBodyHeight = [](int){ return 60.0f; };

	ImGuiIO& io = ImGui::GetIO();
	// Inside node 1 only: left of node 2's left edge, which sits near x=98.
	const ImVec2 inNodeOneOnly(60.0f, 55.0f);
	const ImVec2 inOverlap(150.0f, 100.0f);

	he_ui::Image shot;
	auto frame = [&](const ImVec2& at, bool mouseDown)
	{
		io.MousePos = at;
		io.MouseDown[0] = mouseDown;
		ImGui::NewFrame();
		ImGui::SetNextWindowPos(ImVec2(0, 0));
		ImGui::SetNextWindowSize(ImVec2((float)W, (float)H));
		ImGui::Begin("##canvas", nullptr,
			ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
			ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
		GraphEditor::draw("##ge", m, st, ImVec2((float)W, (float)H));
		ImGui::End();
		ImGui::Render();
		shot = he_ui::rasterize(ImGui::GetDrawData(), W, H);
	};

	// Two settling frames: ImGui resolves hover from the PREVIOUS frame.
	frame(inNodeOneOnly, false);
	frame(inNodeOneOnly, false);
	const he_ui::Image before = shot;
	REQUIRE(before.valid());

	frame(inNodeOneOnly, true);   // grab node 1, where nothing else covers it
	CHECK(st.dragNode == 1);
	// The raise is recorded on the PRESS, not on the first movement: there must be
	// no frame in which the grabbed node is still behind.
	REQUIRE(st.raised.size() == 1);
	CHECK(st.raised[0] == 1);

	frame(inNodeOneOnly, false);  // release
	frame(inNodeOneOnly, false);  // and draw with the new order
	const he_ui::Image after = shot;
	REQUIRE(after.valid());

	// The overlap has to look different now. Counted over the region where the
	// two boxes cross, so a stray pixel elsewhere cannot carry the assertion.
	REQUIRE(before.width == after.width);
	int differing = 0;
	for (int y = 70; y < 130; ++y)
		for (int x = 100; x < 220; ++x)
		{
			std::uint8_t r1, g1, b1, a1, r2, g2, b2, a2;
			before.pixel(x, y, r1, g1, b1, a1);
			after.pixel(x, y, r2, g2, b2, a2);
			if (r1 != r2 || g1 != g2 || b1 != b2) ++differing;
		}
	CHECK(differing > 0);

	// And the hit test agrees with what is drawn: a press in the overlap now
	// takes node 1, which before the raise went to node 2 (the test above pins
	// that direction). Without this, a raised node would look in front while
	// clicks kept falling through to the other one.
	frame(inOverlap, false);
	frame(inOverlap, false);
	frame(inOverlap, true);
	CHECK(st.dragNode == 1);
	CHECK(st.selected == 1);
}

// ── The hover tooltip must describe a Map as a Map ──────────────────────────
// Reported from a screenshot: hovering a Get Variable node for a Map showed the
// output as an array of the VALUE type. The node itself drew the right pin all
// along — it was the tooltip that lied, and the tooltip is the half a reader
// trusts, because it is the one that spells the type out.
//
// The cause: drawPinGlyph took a BOOL for "is a container" and drew the array
// grid for all three kinds. The proof is the KEY colour: a Map glyph paints its
// left column in the key type's colour, so a String key has to be findable in
// the picture.
//
// The words next to the glyph had the same problem for longer: the type read
// "Bool{String:}", which nobody parses as "a map of String to Bool". Both halves
// are checked here — the picture through its pixels, the wording through
// typeLabel(), which is the string the tooltip rasterises. There is no OCR: the
// image says a map glyph was drawn, typeLabel says what was written beside it.
TEST_CASE("Node tooltip: a Map output shows the map glyph, key colour and all")
{
	constexpr int W = 460, H = 260;
	Harness harness(W, H);

	// Map<String, Bool>: two pin types whose colours differ, or the assertion
	// below could not tell the columns apart.
	HorizonCode::Node node;
	node.type      = HorizonCode::NodeType::GetVariable;
	node.s         = "NewVar";
	node.propType  = HorizonCode::PinType::Bool;     // the VALUE type
	node.isArray   = true;
	node.container = HorizonCode::ContainerKind::Map;
	node.keyType   = HorizonCode::PinType::String;

	// The wording, before anything is drawn. Key FIRST, the way the type is read
	// aloud and the way the manual already writes it.
	using PT = HorizonCode::PinType;
	using CK = HorizonCode::ContainerKind;
	CHECK(HcEditorUtil::typeLabel(PT::Bool, true, CK::Map, PT::String) == "Map<String, Bool>");
	CHECK(HcEditorUtil::typeLabel(PT::Bool, true, CK::Array, PT::String) == "Array<Bool>");
	CHECK(HcEditorUtil::typeLabel(PT::String, true, CK::Set, PT::String) == "Set<String>");
	CHECK(HcEditorUtil::typeLabel(PT::Bool, false, CK::None, PT::String) == "Bool");
	// A graph saved before Set/Map existed carries isArray with no kind, and has
	// to keep reading as the array it is.
	CHECK(HcEditorUtil::typeLabel(PT::Bool, true, CK::None, PT::String) == "Array<Bool>");
	// Enum and Struct name their DEFINITION — "Enum" is not a type anybody has.
	CHECK(HcEditorUtil::typeLabel(PT::Struct, false, CK::None, PT::String,
	                              "Content/Types/Loadout.hasset") == "Loadout");
	CHECK(HcEditorUtil::typeLabel(PT::Int, true, CK::Map, PT::Enum, "",
	                              "Content/Types/Team.hasset") == "Map<Team, Int>");

	const std::uint32_t keyCol = HcEditorUtil::pinTypeColor(HorizonCode::PinType::String);
	const std::uint32_t valCol = HcEditorUtil::pinTypeColor(HorizonCode::PinType::Bool);
	REQUIRE(keyCol != valCol);

	// Captured out of the render so the assertions can talk about WHERE the ink
	// is instead of just how much: the glyph sits in the first `line` pixels of
	// the content column, the words start after it.
	float contentX = 0.0f, lineH = 0.0f;

	const he_ui::Image img = shoot("doc-map-pin-tooltip", W, H, 3, [&](int) {
		ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f));
		ImGui::SetNextWindowSize(ImVec2(W - 20.0f, H - 20.0f));
		ImGui::Begin("##maptip", nullptr,
			ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
			ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
		{
			EditorWidgets::WrapText wrap(ImGui::GetFontSize() * 32.0f);
			contentX = ImGui::GetCursorScreenPos().x;
			lineH    = ImGui::GetTextLineHeight();
			HcEditorUtil::drawNodeDoc(node);
		}
		ImGui::End();
	});
	REQUIRE(img.valid());
	REQUIRE(lineH > 0.0f);

	// Exact-colour pixels inside an x band. Exact, because the pin colours are
	// only ever painted flat: anti-aliased edges land on neighbouring values and
	// are not counted, which is what keeps this from matching the whole panel.
	auto countBand = [&](std::uint32_t col, int x0, int x1)
	{
		const std::uint8_t wr = (std::uint8_t)((col >> IM_COL32_R_SHIFT) & 0xFF);
		const std::uint8_t wg = (std::uint8_t)((col >> IM_COL32_G_SHIFT) & 0xFF);
		const std::uint8_t wb = (std::uint8_t)((col >> IM_COL32_B_SHIFT) & 0xFF);
		int n = 0;
		for (int y = 0; y < img.height; ++y)
			for (int x = (x0 < 0 ? 0 : x0); x < (x1 > img.width ? img.width : x1); ++x)
			{
				std::uint8_t r, g, b, a;
				img.pixel(x, y, r, g, b, a);
				if (r == wr && g == wg && b == wb) ++n;
			}
		return n;
	};
	const int glyphEnd = (int)(contentX + lineH) + 1;

	// The value colour is everywhere anyway (the glyph's right column and the
	// "Bool" in the type), so it only guards against an empty render.
	CHECK(countBand(valCol, 0, img.width) > 0);

	// Two separate claims, deliberately not one count over the whole picture.
	// They used to be the same assertion, and then the type label started
	// spelling "String" in the key colour as well — after which a regression to
	// the flat array grid would have gone through unnoticed, on the strength of
	// the WORD alone.
	//
	// The glyph: nothing but a Map paints its left column in the key type's
	// colour, and only the glyph is drawn this far left.
	CHECK(countBand(keyCol, 0, glyphEnd) > 0);
	// The words: the "String" in "Map<String, Bool>", out where the label is.
	CHECK(countBand(keyCol, glyphEnd, img.width) > 0);

}

// ── A type label must not fall apart at the wrap column ─────────────────────
// The label is five separate ImGui items (one per colour), and that is at the
// mercy of whatever wrap column the caller pushed. A piece that STARTS past that
// column gets a wrap width of one pixel and breaks after every character;
// ItemSize then reports the top of that stack as the previous line, so
// SameLine(0,0) puts the rest of the label back ABOVE it. The result is a pile
// of single letters, and no count of pixels notices — the ink is all still
// there, just spread down the panel. So the span is the assertion.
//
// The wrap here is TIGHTER than any real caller's: at the 35 em the tooltips
// actually push, the label starts around 75 px in and never reaches the column,
// so the fault is latent rather than live. It is guarded anyway, because what
// keeps it latent is a pin happening to be called "Value" — nothing structural —
// and this scene is what holds the guard in place.
TEST_CASE("Node tooltip: a type label stays on one line past the wrap column")
{
	// Tall enough that the Outputs row is still in frame once a narrow wrap has
	// stretched the description down the panel — otherwise the label under test
	// is simply off the bottom and the assertions have nothing to look at.
	constexpr int W = 420, H = 520;
	Harness harness(W, H);

	HorizonCode::Node node;
	node.type      = HorizonCode::NodeType::GetVariable;
	node.s         = "SpawnedActorsByTeamIdentifier";
	node.propType  = HorizonCode::PinType::Bool;
	node.isArray   = true;
	node.container = HorizonCode::ContainerKind::Map;
	node.keyType   = HorizonCode::PinType::String;

	const std::uint32_t keyCol = HcEditorUtil::pinTypeColor(HorizonCode::PinType::String);

	float lineH = 0.0f;
	const he_ui::Image img = shoot("doc-long-type-label", W, H, 3, [&](int) {
		ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f));
		ImGui::SetNextWindowSize(ImVec2(W - 20.0f, H - 20.0f));
		ImGui::Begin("##longtip", nullptr,
			ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
			ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
		{
			// Chosen so the column falls INSIDE the label: "Map<" starts before it
			// and "String" after, which is exactly the condition the fault needs.
			EditorWidgets::WrapText wrap(ImGui::GetFontSize() * 6.0f);
			lineH = ImGui::GetTextLineHeight();
			HcEditorUtil::drawNodeDoc(node);
		}
		ImGui::End();
	});
	REQUIRE(img.valid());
	REQUIRE(lineH > 0.0f);

	// Where the key colour is, top to bottom. It belongs to two things only: the
	// map glyph's left column and the word "String" beside it, which sit on the
	// same row — so one line height, plus slack for the two being a pixel or two
	// apart. Character-stacking spreads it over half the panel.
	int minY = img.height, maxY = -1;
	const std::uint8_t wr = (std::uint8_t)((keyCol >> IM_COL32_R_SHIFT) & 0xFF);
	const std::uint8_t wg = (std::uint8_t)((keyCol >> IM_COL32_G_SHIFT) & 0xFF);
	const std::uint8_t wb = (std::uint8_t)((keyCol >> IM_COL32_B_SHIFT) & 0xFF);
	for (int y = 0; y < img.height; ++y)
		for (int x = 0; x < img.width; ++x)
		{
			std::uint8_t r, g, b, a;
			img.pixel(x, y, r, g, b, a);
			if (r == wr && g == wg && b == wb) { if (y < minY) minY = y; if (y > maxY) maxY = y; }
		}
	REQUIRE(maxY >= 0);
	CHECK((float)(maxY - minY) < lineH * 2.0f);
}

// ── The variable list has two looks, and both of them exist ──────────────────
// Preferences ▸ Editor ▸ HorizonCode offers Detailed and Compact. A setting that
// writes a config key nothing reads is worse than no setting, so this renders
// the same variable under both and asserts they differ in the way the page
// promises: Detailed puts the type on a second line, Compact keeps it on one.
//
// This is also where the spelling is checked in the place the complaint came
// from. The list used to append the type in brackets — "NewVar (Bool{String:})"
// — which is two problems in one row: a shape nobody reads, and a name whose
// type is glued to it.
TEST_CASE("Variable rows: Detailed and Compact are two real, different looks")
{
	constexpr int W = 320, H = 160;
	using PT = HorizonCode::PinType;
	using CK = HorizonCode::ContainerKind;

	HcEditorUtil::VariableRowDesc var;
	var.name      = "NewVar";
	var.type      = PT::Bool;        // the VALUE type
	var.isArray   = true;
	var.container = CK::Map;
	var.keyType   = PT::String;

	const std::uint32_t keyCol = HcEditorUtil::pinTypeColor(PT::String);
	const std::uint32_t valCol = HcEditorUtil::pinTypeColor(PT::Bool);
	REQUIRE(keyCol != valCol);

	auto shootStyle = [&](const char* name, HcEditorUtil::VariableRowStyle style,
	                      float& heightOut)
	{
		Harness harness(W, H);
		float h = 0.0f;
		he_ui::Image img = shoot(name, W, H, 3, [&](int) {
			ImGui::SetNextWindowPos(ImVec2(8.0f, 8.0f));
			ImGui::SetNextWindowSize(ImVec2(W - 16.0f, H - 16.0f));
			ImGui::Begin("##vars", nullptr,
				ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
				ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
			const float y0 = ImGui::GetCursorPosY();
			HcEditorUtil::variableRow(var, false, style);
			h = ImGui::GetCursorPosY() - y0;
			ImGui::End();
		});
		heightOut = h;
		return img;
	};

	float detailedH = 0.0f, compactH = 0.0f;
	const he_ui::Image detailed = shootStyle("var-row-detailed",
		HcEditorUtil::VariableRowStyle::Detailed, detailedH);
	const he_ui::Image compact = shootStyle("var-row-compact",
		HcEditorUtil::VariableRowStyle::Compact, compactH);
	REQUIRE(detailed.valid());
	REQUIRE(compact.valid());

	// The promise on the settings page: two lines against one.
	CHECK(detailedH > compactH);

	auto count = [](const he_ui::Image& img, std::uint32_t col)
	{
		const std::uint8_t wr = (std::uint8_t)((col >> IM_COL32_R_SHIFT) & 0xFF);
		const std::uint8_t wg = (std::uint8_t)((col >> IM_COL32_G_SHIFT) & 0xFF);
		const std::uint8_t wb = (std::uint8_t)((col >> IM_COL32_B_SHIFT) & 0xFF);
		int n = 0;
		for (int y = 0; y < img.height; ++y)
			for (int x = 0; x < img.width; ++x)
			{
				std::uint8_t r, g, b, a;
				img.pixel(x, y, r, g, b, a);
				if (r == wr && g == wg && b == wb) ++n;
			}
		return n;
	};

	// Neither look may drop the type: the glyph's key column and the "String" of
	// "Map<String, Bool>" are both painted in the key type's colour, so a row
	// that shows a name and nothing else scores zero here.
	CHECK(count(detailed, keyCol) > 0);
	CHECK(count(compact, keyCol) > 0);
	CHECK(count(detailed, valCol) > 0);
	CHECK(count(compact, valCol) > 0);

	// And the two are actually different pictures — not one look shipped twice.
	REQUIRE(detailed.width == compact.width);
	REQUIRE(detailed.height == compact.height);
	int differing = 0;
	for (int y = 0; y < detailed.height; ++y)
		for (int x = 0; x < detailed.width; ++x)
		{
			std::uint8_t r1, g1, b1, a1, r2, g2, b2, a2;
			detailed.pixel(x, y, r1, g1, b1, a1);
			compact.pixel(x, y, r2, g2, b2, a2);
			if (r1 != r2 || g1 != g2 || b1 != b2) ++differing;
		}
	CHECK(differing > 0);
}

// ── The "+" of a section header ──────────────────────────────────────────────
// The complaint this answers, verbatim: "der + button zum hinzufuegen sollte
// auf einer hoehe mit dem title variables ... sein, das sieht doof aus wenn der
// allein in einer zeile drunter steht". Every call site drew
// SeparatorText("Variables") and then addButton() with nothing between them, so
// the button landed on the next row.
//
// That is a layout claim, and layout is exactly what this harness can answer:
// where the ink for the heading is, and where the ink for the button is.
TEST_CASE("Section header: the + sits on the heading, not on a row below it")
{
	constexpr int W = 360, H = 200;

	// What one scene reports back. Screen coordinates, which are image
	// coordinates here: the harness viewport starts at (0, 0).
	struct Probe
	{
		float  rowTopY   = 0.0f;   // where the heading row starts
		float  rowBotY   = 0.0f;   // and where it ends
		float  sectionH  = 0.0f;   // what the header cost in layout height
		float  labelX0   = 0.0f;   // the heading glyphs' column range
		float  labelX1   = 0.0f;
		float  spacingX  = 0.0f;
		float  frameH    = 0.0f;   // how tall a "+" is
		ImVec2 btnMin{}, btnMax{};
		float  windowLeft = 0.0f;
	};

	// `withButton == false` draws a bare SeparatorText in an otherwise identical
	// scene — the baseline the header must not cost more than.
	auto run = [&](const char* name, bool withButton, Probe& p)
	{
		Harness harness(W, H);
		return shoot(name, W, H, 3, [&](int) {
			ImGui::SetNextWindowPos(ImVec2(8.0f, 8.0f));
			ImGui::SetNextWindowSize(ImVec2(W - 16.0f, H - 16.0f));
			ImGui::Begin("##section", nullptr,
				ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
				ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
				ImGuiWindowFlags_NoSavedSettings);

			const ImGuiStyle& style = ImGui::GetStyle();
			const ImVec2 before = ImGui::GetCursorScreenPos();
			if (withButton)
				EditorWidgets::sectionHeaderAdd("Variables", "##var", "Add a variable");
			else
				ImGui::SeparatorText("Variables");
			const ImVec2 after = ImGui::GetCursorScreenPos();

			p.windowLeft = ImGui::GetWindowPos().x;
			p.rowTopY    = before.y;
			p.rowBotY    = after.y - style.ItemSpacing.y;
			p.sectionH   = after.y - before.y;
			p.spacingX   = style.ItemSpacing.x;
			p.frameH     = ImGui::GetFrameHeight();
			// SeparatorTextAlign.x is 0 in this theme, so the label starts one
			// SeparatorTextPadding.x in from the row's left edge. Reading the
			// range from the style rather than from the picture keeps the two
			// column bands below independent of what was actually drawn.
			p.labelX0 = before.x + style.SeparatorTextPadding.x;
			p.labelX1 = p.labelX0 + ImGui::CalcTextSize("Variables").x;
			// The helper leaves the "+" as the last submitted item on purpose.
			if (withButton)
			{
				p.btnMin = ImGui::GetItemRectMin();
				p.btnMax = ImGui::GetItemRectMax();
			}

			// Content underneath, so a header that pushed the cursor down has
			// somewhere visible to push it to.
			ImGui::TextUnformatted("Health");
			ImGui::TextUnformatted("Score");
			ImGui::End();
		});
	};

	Probe hdr, plain;
	const he_ui::Image img = run("section-header-add", true, hdr);
	run("section-header-plain", false, plain);
	REQUIRE(img.valid());

	// ── 1. The section costs no more height than the heading alone ───────────
	// Red for the layout that prompted this: SeparatorText() followed by a bare
	// addButton() spends one ItemSpacing.y plus a whole GetFrameHeight() extra,
	// and everything below the header slides down by that much. Also red for a
	// helper that positions the button but forgets to put the cursor back.
	CHECK(hdr.sectionH == doctest::Approx(plain.sectionH));

	// ── 2. Heading and button share the same rows ────────────────────────────
	// "Ink" is anything that is not the panel's own background. Sampled from the
	// window's top padding band rather than computed: the rasteriser blends in
	// 8-bit sRGB and nothing at all is drawn up there.
	std::uint8_t bgR, bgG, bgB, bgA;
	img.pixel(int(hdr.windowLeft) + 40, int(hdr.rowTopY) - 4, bgR, bgG, bgB, bgA);
	auto isInk = [&](int x, int y)
	{
		std::uint8_t r, g, b, a;
		img.pixel(x, y, r, g, b, a);
		return std::abs(int(r) - int(bgR)) + std::abs(int(g) - int(bgG))
		     + std::abs(int(b) - int(bgB)) > 12;
	};

	// The rows a column band has ink on. Returns false for an empty band, so an
	// implementation that draws no button cannot pass the overlap test below by
	// having nothing to disagree with.
	auto inkRows = [&](int x0, int x1, int y0, int y1, int& top, int& bot)
	{
		bool any = false;
		for (int y = y0; y <= y1; ++y)
			for (int x = x0; x <= x1; ++x)
				if (isInk(x, y))
				{
					if (!any) { top = y; any = true; }
					bot = y;
					break;
				}
		return any;
	};

	// The heading's own columns: past the short rule stub that SeparatorText
	// draws to the LEFT of the label, and stopping before the rule picks up
	// again on the right, so this band holds the glyphs and nothing else.
	int labelTop = 0, labelBot = 0;
	const bool labelInked = inkRows(int(hdr.labelX0) + 1, int(hdr.labelX1) - 1,
	                                int(hdr.rowTopY), int(hdr.rowBotY),
	                                labelTop, labelBot);
	// The button's own columns, inset so the rounded corners' antialiasing is
	// not what the span is measured from — and scanned over the HEADING ROW
	// only, never past it. That bound is the point: a button that fell onto the
	// row below leaves these rows to the separator's rule, which also inks them.
	int btnTop = 0, btnBot = 0;
	const bool btnInked = inkRows(int(hdr.btnMin.x) + 3, int(hdr.btnMax.x) - 3,
	                              int(hdr.rowTopY), int(hdr.rowBotY),
	                              btnTop, btnBot);
	REQUIRE(labelInked);
	REQUIRE(btnInked);

	// So what is found here has to be a BLOCK, not a line: the "+" fills a
	// GetFrameHeight() square, a rule crossing the same columns is two pixels
	// tall. This is the assertion that stays red for the layout as it shipped —
	// SeparatorText() then addButton() with nothing between them leaves the rule
	// running through this band and the button a whole row further down, which
	// scores 2 here instead of the twenty-odd a button scores.
	const float rowH  = hdr.rowBotY - hdr.rowTopY;
	const int   solid = int(hdr.frameH < rowH ? hdr.frameH : rowH) - 4;
	INFO("button ink in the heading row: " << (btnBot - btnTop + 1)
	     << " rows, expected at least " << solid);
	CHECK(btnBot - btnTop + 1 >= solid);

	// And this is the complaint itself, as an assertion: heading and button
	// share rows. Red the moment the "+" drops onto a line of its own.
	INFO("heading rows " << labelTop << ".." << labelBot
	     << ", button rows " << btnTop << ".." << btnBot);
	CHECK(labelTop <= btnBot);
	CHECK(btnTop <= labelBot);

	// And it is CENTRED on the row rather than merely somewhere on it. The two
	// are not the same height — a "+" is GetFrameHeight(), the row is the text
	// plus twice SeparatorTextPadding.y — so "equal margins above and below" is
	// the only spelling of centred that does not depend on which of them happens
	// to be taller in a given theme. Red for a button left at the row's top
	// edge, which is where a plain SameLine() puts it.
	//
	// One pixel of slack, and one only: the offset is truncated to whole pixels,
	// so a row whose spare height is odd splits it 4/5 rather than 4.5/4.5.
	const float above = hdr.btnMin.y - hdr.rowTopY;
	const float below = hdr.rowBotY  - hdr.btnMax.y;
	INFO("margin above the + " << above << ", below " << below);
	CHECK(std::fabs(above - below) <= 1.0f);

	// ── 3. The rule stops short of the button ────────────────────────────────
	// SeparatorText draws its line out to the window's work rect, so the naive
	// repair — SeparatorText() + SameLine() + addButton() — puts the button ON
	// the line instead of after it. The helper narrows the work rect for the
	// duration of the call, which leaves exactly one ItemSpacing.x of clear
	// space before the button. Insetting by two columns on each side keeps an
	// antialiased line END from reading as a line that never stopped.
	const int gapX0 = int(hdr.btnMin.x - hdr.spacingX) + 2;
	const int gapX1 = int(hdr.btnMin.x) - 2;
	REQUIRE(gapX1 >= gapX0);
	int gapInk = 0;
	for (int y = int(hdr.rowTopY); y <= int(hdr.rowBotY); ++y)
		for (int x = gapX0; x <= gapX1; ++x)
			if (isInk(x, y)) ++gapInk;
	INFO("ink between the rule's end and the button: " << gapInk);
	CHECK(gapInk == 0);

	// And the button really is at the right-hand end of the row, not tucked in
	// behind the label — red for a helper that only fixed the height.
	CHECK(hdr.btnMin.x > hdr.labelX1);
}

// ── A dropdown on a pin has to FIT on the pin ────────────────────────────────
// The inline editor slot was invented for a number box and sized for one. A
// string pin that offers a list needs more: the name has to be readable, and the
// arrow that says "this is a list" sits at the right-hand end, which is the
// first thing a slot too narrow throws away. Both halves are visible only in
// pixels, so they are checked in pixels.
TEST_CASE("ui shot: a pin's dropdown fits inside its node")
{
	constexpr int W = 420, H = 200;
	Harness harness(W, H);

	// One engine call, shaped like Play Animation: a reference, a name that is
	// a list, a flag, and a second name that is a list.
	HorizonCode::Node node;
	node.type = HorizonCode::NodeType::EngineCall;
	node.s = "UI.Widget.playClip";
	node.hasArg = true;   // exec node
	node.params = { { "widget", HorizonCode::PinType::Ref },
	                { "clip", HorizonCode::PinType::String },
	                { "restoreAfterCompleted", HorizonCode::PinType::Bool },
	                { "direction", HorizonCode::PinType::String } };
	node.results = { { "ok", HorizonCode::PinType::Bool } };
	{
		HorizonCode::Value v; v.type = HorizonCode::PinType::String; v.s = "Ping Pong";
		node.pinDefaults[3] = v;   // data-in 3 = direction
		v.s = "FadeIn";
		node.pinDefaults[1] = v;   // data-in 1 = clip
	}

	GraphEditor::Model m;
	GraphEditor::State st;
	st.pan = ImVec2(0.0f, 0.0f);
	st.zoom = 1.0f;
	m.nodeIds = []{ return std::vector<int>{ 1 }; };
	m.getPos  = [](int, float& x, float& y){ x = 30.0f; y = 30.0f; };
	m.setPos  = [](int, float, float){};
	m.title   = [](int){ return std::string("Play Animation"); };
	m.headerColor = [](int){ return IM_COL32(60, 60, 70, 255); };
	m.links   = []{ return std::vector<std::array<int, 4>>{}; };
	m.connect = [](int, int, int, int){ return false; };
	// The pins as the graph sees them: [exec in][exec out][data ins][data outs].
	m.pins = [](int)
	{
		std::vector<GraphEditor::Pin> pins;
		pins.push_back({ 0, "",          IM_COL32(230, 230, 230, 255), true,  true  });
		pins.push_back({ 1, "",          IM_COL32(230, 230, 230, 255), false, true  });
		pins.push_back({ 2, "Widget",    IM_COL32(120, 180, 240, 255), true,  false });
		pins.push_back({ 3, "Animation", IM_COL32(240, 180, 120, 255), true,  false });
		pins.push_back({ 4, "Restore",   IM_COL32(200, 120, 200, 255), true,  false });
		pins.push_back({ 5, "Direction", IM_COL32(240, 180, 120, 255), true,  false });
		pins.push_back({ 6, "Ok",        IM_COL32(200, 120, 200, 255), false, false });
		return pins;
	};
	m.pinHasInlineEditor = [&node](int, int pin)
	{ return HcEditorUtil::pinSupportsInlineDefault(node, pin); };
	m.pinInlineEditorWidth = [&node](int, int pin)
	{ return HcEditorUtil::pinInlineEditorWidth(node, pin); };
	m.drawPinInlineEditor = [&node](int, int pin)
	{
		bool committed = false;
		HcEditorUtil::drawPinDefaultEditor(node, pin, committed,
			[](const HorizonCode::Node& n, const std::string& param)
			{
				// Both halves, in the order the real canvas asks them. The HOST
				// half is what a widget editor answers with — the clips this
				// asset carries — and it is the reason the animation pin is a
				// list at all: no widget behind the node, no animations, and the
				// pin falls back to a text box, which is right but is NOT what
				// somebody editing a widget sees.
				if (param == "clip")
					return std::vector<std::string>{ "FadeIn", "Pulse", "SlideOut" };
				// A string direction pin with a list, as a host may answer one (the
				// engine's own direction is an enum pin now, with its enum combo).
				if (param == "direction")
					return std::vector<std::string>{ "Forward", "Backward", "Ping Pong" };
				return HcEditorUtil::engineParamChoices(n, param, nullptr);
			});
	};

	// Where the canvas puts the editor column, asked of the canvas itself
	// (past the longest input label). Captured during the frame, because the
	// measurement needs the font.
	float editorX = 0.0f, originX = 0.0f, originY = 0.0f;
	const he_ui::Image img = shoot("graph-pin-dropdown", W, H, 3, [&](int)
	{
		ImGui::SetNextWindowPos(ImVec2(0, 0));
		ImGui::SetNextWindowSize(ImVec2((float)W, (float)H));
		ImGui::Begin("##canvas", nullptr,
			ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
			ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
		editorX = GraphEditor::nodeLayout(m, 1).editorX;
		// Where graph (0,0) lands on screen: the canvas draws from the cursor,
		// and with no pan and zoom 1 that is the whole transform.
		originX = ImGui::GetCursorScreenPos().x;
		originY = ImGui::GetCursorScreenPos().y;
		GraphEditor::draw("##ge", m, st, ImVec2((float)W, (float)H));
		ImGui::End();
	});
	REQUIRE(img.valid());
	REQUIRE(editorX > 0.0f);

	// What the canvas laid out: the node grew by what the widest editor asked
	// for beyond the default slot, and the slot itself starts in a column past
	// the longest label. Measured from the picture rather than from an absolute
	// number, because where the canvas puts its origin is its own business.
	const float slotW = HcEditorUtil::pinInlineEditorWidth(node, 3);
	const float extra = slotW - GraphEditor::kPinEditorW;
	CHECK(extra > 0.0f);   // a string pin really does ask for more room

	auto isInk = [&](int x, int y)
	{
		std::uint8_t r, g, b, a;
		img.pixel(x, y, r, g, b, a);
		return std::abs(int(r) - int(kBgR)) + std::abs(int(g) - int(kBgG)) +
		       std::abs(int(b) - int(kBgB)) > 24;
	};

	// The rows to look at. The left column starts with the EXEC pin, so Animation
	// is the third row under the title bar and Direction the fifth.
	auto rowBand = [&](float row, int& y0, int& y1)
	{
		const float y = originY + 30.0f + GraphEditor::kTitleH + row * GraphEditor::kRowH;
		y0 = int(y) - 8; y1 = int(y) + 8;
	};
	int y0 = 0, y1 = 0;
	rowBand(4.5f, y0, y1);   // Direction

	// 1. The ARROW is drawn at the right-hand end of the slot. Bright pixels,
	//    not any ink: the frame's background fills the slot whatever happens to
	//    the widget inside it, so counting ink here would pass for a control
	//    laid out to the whole canvas and clipped back to a stub — which is the
	//    bug this is about, and which leaves the arrow outside.
	auto isGlyph = [&](int x, int y)
	{
		std::uint8_t r, g, b, a;
		img.pixel(x, y, r, g, b, a);
		return r > 150 && g > 150 && b > 150;
	};
	// Node and slot in screen pixels, from the transform the canvas used.
	const int nodeLeft  = int(originX + 30.0f);
	const int slotRight = int(originX + 30.0f + editorX + slotW);
	int arrowInk = 0;
	for (int y = y0; y < y1; ++y)
		for (int x = slotRight - 18; x < slotRight - 2; ++x)
			if (isGlyph(x, y)) ++arrowInk;
	INFO("the dropdown's arrow, in bright pixels: " << arrowInk
	     << " (band x " << (slotRight - 18) << ".." << (slotRight - 2)
	     << ", y " << y0 << ".." << y1 << ", editorX " << editorX << ")");
	CHECK(arrowInk > 10);

	// …and the ANIMATION pin is the same control, for the same reason. It comes
	// from the host rather than from the shared vocabularies, which is the one
	// difference between the two rows and the one worth a second look.
	int animRow0 = 0, animRow1 = 0;
	rowBand(2.5f, animRow0, animRow1);
	int animArrow = 0;
	for (int y = animRow0; y < animRow1; ++y)
		for (int x = slotRight - 18; x < slotRight - 2; ++x)
			if (isGlyph(x, y)) ++animArrow;
	INFO("the animation pin's arrow, in bright pixels: " << animArrow);
	CHECK(animArrow > 10);

	// 2. …because the NODE made room for it. Its right edge is the last ink on
	//    the row, and it has to stand beyond both the default width and the end
	//    of the control. Without the growth the arrow would sit on the edge or
	//    outside it.
	int nodeRight = 0;
	for (int y = y0; y < y1; ++y)
		for (int x = W - 5; x > nodeLeft; --x)
			if (isInk(x, y)) { nodeRight = std::max(nodeRight, x); break; }
	INFO("node " << nodeLeft << ".." << nodeRight << " (" << (nodeRight - nodeLeft)
	     << " wide, default is " << int(GraphEditor::kNodeW) << "), slot ends at " << slotRight);
	CHECK(nodeRight - nodeLeft > int(GraphEditor::kNodeW));
	CHECK(slotRight < nodeRight - 2);
}

// ── An Enum pin is a dropdown too ────────────────────────────────────────────
// Bool/Int/Float/Double/String pins get a default right on the node (the test
// above); an Enum pin used to fall through pinSupportsInlineDefault to nothing
// at all — no text box, no combo, just a wire-only slot, so the only way to set
// one without a wire was to drop a separate "Enum Value" literal node and wire
// it in. It is a closed, named set exactly like the String-with-choices case,
// so it gets the same inline combo (drawLiteralNodeBody already draws it for
// the literal node's OWN body; this is the same list, anchored to a pin).
TEST_CASE("ui shot: an enum pin becomes a dropdown right on the node")
{
	using HE::EnumDef;
	using HE::EnumEntry;
	using HE::TypeRegistry;
	using P = HorizonCode::PinType;

	// The registry is process-global; every path registered here is removed
	// again so other suites in this binary still see an empty one.
	struct RegistryCleanup
	{
		std::vector<std::string> paths;
		~RegistryCleanup()
		{ for (const auto& p : paths) TypeRegistry::instance().removeType(p); }
	} cleanup;

	const std::string kPresetPath = "Test/HiveQualityPreset.hasset";
	{
		EnumDef def;
		def.name = "HiveQualityPreset"; def.assetPath = kPresetPath;
		def.entries = { { "Low", 0 }, { "Medium", 1 }, { "High", 2 }, { "Ultra", 3 } };
		TypeRegistry::instance().registerEnum(def);
		cleanup.paths.push_back(kPresetPath);
	}

	constexpr int W = 300, H = 140;
	Harness harness(W, H);

	// Shaped like an engine call with one Enum parameter (the layout an actual
	// quality-preset node would have, had the row taken Enum over String) — the
	// pin mechanics below only look at the TYPE, so this stands in for any node
	// with an Enum data-in.
	HorizonCode::Node node;
	node.type   = HorizonCode::NodeType::EngineCall;
	node.s      = "test.setPreset";
	node.hasArg = true;
	node.params = { { "preset", P::Enum, false, kPresetPath } };
	const int presetPin = 2;   // [exec in][exec out][preset]

	CHECK(HcEditorUtil::pinSupportsInlineDefault(node, presetPin));
	const float slotW = HcEditorUtil::pinInlineEditorWidth(node, presetPin);
	CHECK(slotW > GraphEditor::kPinEditorW);   // a name needs the same room a string does

	const he_ui::Image img = shoot("graph-enum-pin-dropdown", W, H, 3, [&](int) {
		ImGui::SetNextWindowPos(ImVec2(0, 0));
		ImGui::SetNextWindowSize(ImVec2((float)W, (float)H));
		ImGui::Begin("##enumpin", nullptr,
			ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
			ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
		ImGui::SetNextItemWidth(slotW);
		bool committed = false;
		HcEditorUtil::drawPinDefaultEditor(node, presetPin, committed);
		ImGui::End();
	});
	REQUIRE(img.valid());
	// Drawn at all (the combo preview, "Low", plus its arrow) — the coarse bar
	// the rest of this file holds controls to.
	CHECK(img.inkedPixels(kBgR, kBgG, kBgB) > 40);

	// The pin's stored default followed the pin, not whatever it happened to
	// hold before: type Enum, typeName the PIN's definition (not empty — a
	// value that forgot which enum it belongs to can't look its name up again),
	// and the registry's first entry (value 0, "Low") as the seeded default.
	auto it = node.pinDefaults.find(0);   // data-in 0 = the only data-in
	REQUIRE(it != node.pinDefaults.end());
	CHECK(it->second.type == P::Enum);
	CHECK(it->second.typeName == kPresetPath);
	CHECK(it->second.i == 0);

	// An Enum pin whose definition asset is gone (renamed out from under it, or
	// never resolved) still supports the inline slot — it just says so instead
	// of crashing or silently falling back to a text box the value can never
	// round-trip through.
	HorizonCode::Node orphan;
	orphan.type   = HorizonCode::NodeType::EngineCall;
	orphan.s      = "test.setPreset";
	orphan.hasArg = true;
	orphan.params = { { "preset", P::Enum, false, "Test/Gone.hasset" } };
	CHECK(HcEditorUtil::pinSupportsInlineDefault(orphan, presetPin));
	const he_ui::Image img2 = shoot("graph-enum-pin-no-definition", W, H, 3, [&](int) {
		ImGui::SetNextWindowPos(ImVec2(0, 0));
		ImGui::SetNextWindowSize(ImVec2((float)W, (float)H));
		ImGui::Begin("##enumpin2", nullptr,
			ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
			ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
		bool committed = false;
		HcEditorUtil::drawPinDefaultEditor(orphan, presetPin, committed);
		ImGui::End();
	});
	REQUIRE(img2.valid());
	CHECK(img2.inkedPixels(kBgR, kBgG, kBgB) > 20);   // "(no definition)" still drew something

	// A bit-flags enum (Respond To Report's responses): the pin holds a SET, so
	// a value no single entry names (Flag | Telemetry) is drawn and kept as it
	// is, never reset to "(pick)" or to the first entry.
	REQUIRE(HE::impl::find("Net.AntiCheat.AntiCheatReport.respond") != nullptr);   // registers the enum
	HorizonCode::Node flagsNode;
	flagsNode.type   = HorizonCode::NodeType::EngineCall;
	flagsNode.s      = "Net.AntiCheat.AntiCheatReport.respond";
	flagsNode.hasArg = true;
	flagsNode.params = { { "report", P::Int }, { "responses", P::Enum, false, "engine:Net.AntiCheat.AntiCheatResponse" } };
	HorizonCode::Value set = HorizonCode::Value::ofInt(12);
	set.type = P::Enum;
	set.typeName = "engine:Net.AntiCheat.AntiCheatResponse";
	flagsNode.pinDefaults[1] = set;
	const he_ui::Image img3 = shoot("graph-enum-flags-pin", W, H, 3, [&](int) {
		ImGui::SetNextWindowPos(ImVec2(0, 0));
		ImGui::SetNextWindowSize(ImVec2((float)W, (float)H));
		ImGui::Begin("##flagspin", nullptr,
			ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
			ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
		bool committed = false;
		HcEditorUtil::drawPinDefaultEditor(flagsNode, 3, committed);
		ImGui::End();
	});
	REQUIRE(img3.valid());
	CHECK(img3.inkedPixels(kBgR, kBgG, kBgB) > 40);   // "Telemetry | Flag"
	CHECK(flagsNode.pinDefaults.at(1).i == 12);
}

TEST_CASE("ui shot: a Bool pin starts at the registry's default, and an author's own tick stays")
{
	using P = HorizonCode::PinType;
	const HE::impl::ApiFn* fn = HE::impl::find("World.Entity.setParent");
	REQUIRE(fn != nullptr);
	Harness harness(200, 60);
	HorizonCode::Node node;
	node.type   = HorizonCode::NodeType::EngineCall;
	node.s      = fn->id;
	node.hasArg = true;
	for (const auto& p : fn->params) node.params.push_back(HE::impl::toFuncParam(p));
	const auto draw = [&](const char* name) {
		return shoot(name, 200, 60, 3, [&](int) {
			ImGui::SetNextWindowPos(ImVec2(0, 0));
			ImGui::SetNextWindowSize(ImVec2(200, 60));
			ImGui::Begin("##boolpin", nullptr,
				ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
				ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
			bool committed = false;
			HcEditorUtil::drawPinDefaultEditor(node, 4, committed);   // [exec in][exec out][entity][parent][keepWorld]
			ImGui::End();
		});
	};
	REQUIRE(draw("graph-bool-pin-default").valid());
	REQUIRE(node.pinDefaults.count(2) == 1);
	CHECK(node.pinDefaults.at(2).type == P::Bool);
	CHECK(node.pinDefaults.at(2).b);
	node.pinDefaults[2] = HorizonCode::Value::ofBool(false);
	REQUIRE(draw("graph-bool-pin-unticked").valid());
	CHECK_FALSE(node.pinDefaults.at(2).b);
}

// ── Mesh material slots ──────────────────────────────────────────────────────
// The list both mesh tabs show: one row per section with a material picker.
// Drawn here over an in-memory mesh with a plain button standing in for the
// picker (the panels hand in assetDropSlot, which needs the editor's context),
// which is exactly why the list takes the widget as a parameter. What the scene
// checks is the part with no other witness: what an empty slot SAYS, what an
// assignment writes into the table, that slot 0 mirrors into the mesh-level
// material and that the session steps it all back.
TEST_CASE("ui shot: a mesh's material slots, assigned and undone")
{
	namespace MS = HE::Ed::MeshMaterialSlots;
	constexpr int W = 420, H = 260;
	Harness harness(W, H);

	ContentManager cm;
	MaterialAsset stone; stone.name = "Stone"; stone.path = "Materials/Stone.hasset";
	MaterialAsset wood;  wood.name  = "Wood";  wood.path  = "Materials/Wood.hasset";
	const HE::UUID stoneId = cm.registerMaterial(std::move(stone));
	const HE::UUID woodId  = cm.registerMaterial(std::move(wood));
	REQUIRE(stoneId != HE::UUID{});
	REQUIRE(woodId  != HE::UUID{});

	// Three sections: slot 0 bound, slot 1 unassigned, slot 2 pointing at a
	// material that is not there — every state a row can be in.
	StaticMeshAsset mesh;
	mesh.name = "Crate";
	mesh.indices.resize(36);
	mesh.materialPath = "Materials/Stone.hasset";
	mesh.sections = {
		{ 0,  12, "Materials/Stone.hasset", {} },
		{ 12, 12, "",                       {} },
		{ 24, 12, "Materials/Gone.hasset",  {} },
	};
	const HE::UUID meshId = cm.registerStaticMesh(std::move(mesh));
	REQUIRE(meshId != HE::UUID{});

	MS::Session session;
	MS::Table   table = MS::tableOf(*cm.getStaticMesh(meshId));
	REQUIRE(table.sections.size() == 3);

	// The stand-in picker: draws a button with what the real one would show,
	// records the empty text it was handed, and on request "picks" a material.
	std::vector<std::string> shown(3);
	int    assignSlot = -1;
	HE::UUID assignId;
	auto slot = [&](size_t i, HE::UUID& target, const char* emptyText) {
		std::string label = emptyText;
		if (target != HE::UUID{})
			if (const MaterialAsset* m = cm.getMaterial(target)) label = m->name;
		shown[i] = label;
		ImGui::Button((label + "##slot" + std::to_string(i)).c_str());
		if (static_cast<int>(i) == assignSlot)
		{
			assignSlot = -1;
			target = assignId;
			return assignId == HE::UUID{} ? EditorWidgets::SlotAction::Cleared
			                              : EditorWidgets::SlotAction::Assigned;
		}
		return EditorWidgets::SlotAction::None;
	};

	bool changedThisFrame = false;
	auto scene = [&](int) {
		ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f));
		ImGui::SetNextWindowSize(ImVec2(W - 20.0f, H - 20.0f));
		ImGui::Begin("Mesh Viewer", nullptr,
		             ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
		             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse);
		{
			Help::Scope scope("Mesh Viewer");
			EditorWidgets::WrapText wrap;
			ImGui::Text("Vertices  8");
			ImGui::Text("Triangles 12");
			changedThisFrame = MS::draw(&cm, table, session, slot);
		}
		ImGui::End();
		EditorWidgets::drawQueuedHelp();
	};

	// 1. As loaded: slot 0 names its material, slot 1 says it follows slot 0,
	//    slot 2 names the path it cannot find — never a bare "(none)" for a
	//    reference that is still in the asset.
	const he_ui::Image img = shoot("mesh-material-slots", W, H, 3, scene);
	REQUIRE(img.valid());
	CHECK(img.inkedPixels(kBgR, kBgG, kBgB) > 3000);
	CHECK(shown[0] == "Stone");
	CHECK(shown[1] == "(same as slot 0)");
	CHECK(shown[2] == "(missing: Materials/Gone.hasset)");
	CHECK_FALSE(changedThisFrame);
	// The missing one was looked for once and remembered, not retried per frame.
	CHECK(session.missing.count("Materials/Gone.hasset") == 1);
	// Seeded with the as-loaded table: nothing to undo yet.
	CHECK_FALSE(session.canUndo());

	// 2. Assign slot 1 → written as the material's PATH (the editor's form of
	//    the reference); the mesh-level material is NOT touched — that is slot 0's.
	assignSlot = 1; assignId = woodId;
	shoot("mesh-material-slots-assign", W, H, 1, scene);
	CHECK(changedThisFrame);
	CHECK(table.sections[1].materialPath == "Materials/Wood.hasset");
	CHECK(table.sections[1].materialId == HE::UUID{});
	CHECK(table.ownPath == "Materials/Stone.hasset");
	CHECK(session.canUndo());
	shoot("mesh-material-slots-assigned", W, H, 1, scene);
	CHECK(shown[1] == "Wood");

	// 3. Assign slot 0 → the mirror moves with it (Assets.h: the mesh's own
	//    material equals slot 0, and the single-material draw paths read it).
	assignSlot = 0; assignId = woodId;
	shoot("mesh-material-slots-slot0", W, H, 1, scene);
	CHECK(changedThisFrame);
	CHECK(table.sections[0].materialPath == "Materials/Wood.hasset");
	CHECK(table.ownPath == "Materials/Wood.hasset");
	CHECK(table.ownId == HE::UUID{});

	// 4. Clear slot 0 → no material at all, mirror included.
	assignSlot = 0; assignId = HE::UUID{};
	shoot("mesh-material-slots-clear", W, H, 1, scene);
	CHECK(changedThisFrame);
	CHECK(table.sections[0].materialPath.empty());
	CHECK(table.ownPath.empty());
	shoot("mesh-material-slots-cleared", W, H, 1, scene);
	CHECK(shown[0] == "(none)");

	// 5. Undo, three times: each step is the table as it was before that edit,
	//    down to the floor — and one more is refused rather than wrapping.
	MS::Table restored;
	REQUIRE(session.step(-1, restored));
	CHECK(restored.sections[0].materialPath == "Materials/Wood.hasset");
	CHECK(restored.ownPath == "Materials/Wood.hasset");
	REQUIRE(session.step(-1, restored));
	CHECK(restored.sections[0].materialPath == "Materials/Stone.hasset");
	CHECK(restored.sections[1].materialPath == "Materials/Wood.hasset");
	REQUIRE(session.step(-1, restored));
	CHECK(restored.sections[1].materialPath.empty());
	CHECK(restored.ownPath == "Materials/Stone.hasset");
	CHECK_FALSE(session.canUndo());
	CHECK_FALSE(session.step(-1, restored));
	// …and redo walks forward again.
	CHECK(session.canRedo());
	REQUIRE(session.step(+1, restored));
	CHECK(restored.sections[1].materialPath == "Materials/Wood.hasset");

	// 6. Written back, the table is what the loader's shape promises: the
	//    section bytes survive a round trip through the asset unchanged.
	StaticMeshAsset* live = cm.getStaticMeshMutable(meshId);
	REQUIRE(live != nullptr);
	MS::applyTo(restored, *live);
	CHECK(live->materialPath == "Materials/Stone.hasset");
	CHECK(live->sections.size() == 3);
	CHECK(live->sections[1].materialPath == "Materials/Wood.hasset");
	CHECK(MS::tableOf(*live) == restored);
}

// The keyboard half: Cmd/Ctrl+Z over the tab steps the session, Shift+Z steps
// it forward, and neither fires while the pointer is somewhere else — the
// world's undo owns the keys everywhere but here.
TEST_CASE("mesh material slots: undo keys step the session only over the tab")
{
	namespace MS = HE::Ed::MeshMaterialSlots;
	constexpr int W = 400, H = 200;
	Harness harness(W, H);

	MS::Session session;
	MS::Table   floor;
	floor.sections = { { 0, 6, "", {} } };
	session.seed(floor);
	MS::Table edited = floor;
	edited.sections[0].materialPath = "Materials/Wood.hasset";
	edited.ownPath = "Materials/Wood.hasset";
	session.push(edited);

	MS::Table out;
	bool stepped = false;
	ImGuiIO& io = ImGui::GetIO();
	auto frame = [&](float mx, float my, bool z, bool shift) {
		io.AddMousePosEvent(mx, my);
		io.AddKeyEvent(ImGuiMod_Ctrl, z);
		io.AddKeyEvent(ImGuiMod_Shift, z && shift);
		io.AddKeyEvent(ImGuiKey_Z, z);
		ImGui::NewFrame();
		ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f));
		ImGui::SetNextWindowSize(ImVec2(200.0f, 150.0f));
		ImGui::Begin("Tab", nullptr, ImGuiWindowFlags_NoSavedSettings);
		ImGui::BeginChild("pane", ImVec2(0, 0), true);
		ImGui::TextUnformatted("slots");
		ImGui::EndChild();
		stepped = MS::handleUndoKeys(out, session);
		ImGui::End();
		ImGui::Render();
	};

	frame(60.0f, 60.0f, false, false);   // settle: the window needs a frame to exist
	frame(60.0f, 60.0f, false, false);
	// Over the tab: Cmd+Z undoes to the floor.
	frame(60.0f, 60.0f, true, false);
	CHECK(stepped);
	CHECK(out.sections[0].materialPath.empty());
	CHECK_FALSE(session.canUndo());
	frame(60.0f, 60.0f, false, false);   // key up
	// Shift+Cmd+Z redoes.
	frame(60.0f, 60.0f, true, true);
	CHECK(stepped);
	CHECK(out.sections[0].materialPath == "Materials/Wood.hasset");
	frame(60.0f, 60.0f, false, false);
	// Off the tab: nothing happens, the session stays where it was.
	frame(350.0f, 180.0f, true, false);
	CHECK_FALSE(stepped);
	CHECK(session.canUndo());
	frame(350.0f, 180.0f, false, false);
}

// ── The Sequencer's strip ────────────────────────────────────────────────────
// The scrub, the key hit boxes and the zoom are asserted in
// test_sequencer_timeline.cpp; what has no witness there is the PICTURE — a
// ruler with labels, a row per track with its name and value, diamonds on the
// lane, a playhead. This is the coarse check that all of it draws, plus the one
// colour question worth asking: the playhead line lands where the arithmetic
// says the playhead is.
TEST_CASE("ui shot: sequencer strip with two tracks and a playhead")
{
	namespace Seq = HE::Ed::Sequencer;
	constexpr int W = 640, H = 200;
	Harness harness(W, H);

	PropertyAnimClipAsset clip;
	clip.duration = 2.0f;
	PropertyAnimChannel pos;
	pos.target = PropTarget::PosX;
	pos.times  = { 0.0f, 0.5f, 2.0f };
	pos.values = { 0.0f, 1.0f, 3.0f };
	PropertyAnimChannel rough;
	rough.target = PropTarget::MatRoughness;
	rough.times  = { 0.0f, 1.0f };
	rough.values = { 0.2f, 0.8f };
	clip.channels = { pos, rough };

	Seq::View view;
	view.playhead = 0.5f;
	view.trackSel = 0;
	view.keySel   = 1;
	Seq::Result res;

	const he_ui::Image img = shoot("sequencer_strip", W, H, 3, [&](int) {
		ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
		ImGui::SetNextWindowSize(ImVec2(float(W), float(H)));
		ImGui::Begin("Sequencer", nullptr,
		             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
		             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
		res = Seq::draw(clip, view, ImVec2(0.0f, 0.0f));
		ImGui::End();
	});
	REQUIRE(img.valid());
	// Ruler, two rows, names, values, diamonds: a strip this size draws
	// thousands of pixels, and a blank one would be the bug this exists for.
	CHECK(img.inkedPixels(kBgR, kBgG, kBgB) > 20000);

	// The playhead's warm line stands at xOf(0.5 s), through the rows. Read a
	// pixel on it below the ruler and one a dozen pixels to the side: the line
	// is bright, the lane beside it is not.
	const HE::Ed::UITimelineView tv{ res.laneX, res.laneW, clip.duration, view.zoom, view.scroll };
	const int px = int(std::lround(tv.xOf(0.5f)));
	const int py = int(res.top + Seq::metrics().rulerH + 2.0f + Seq::metrics().rowH * 1.5f);
	std::uint8_t r, g, b, a;
	img.pixel(px, py, r, g, b, a);
	CHECK(int(r) > 180);
	img.pixel(px + 14, py + 8, r, g, b, a);
	CHECK(int(r) < 90);
}

// The same clip in curve view: the track list stays on the left, the right is
// one graph of the selected track. The one thing worth reading off the picture
// is that the curve is where the arithmetic says — a straight line between the
// keys, in the track's group colour — and that the value axis reported back is
// the one it was drawn with.
TEST_CASE("ui shot: sequencer curve view of one track")
{
	namespace Seq = HE::Ed::Sequencer;
	constexpr int W = 640, H = 240;
	Harness harness(W, H);

	PropertyAnimClipAsset clip;
	clip.duration = 2.0f;
	PropertyAnimChannel pos;
	pos.target = PropTarget::PosX;
	pos.times  = { 0.0f, 0.5f, 2.0f };
	pos.values = { 0.0f, 1.0f, 3.0f };
	PropertyAnimChannel rough;
	rough.target = PropTarget::MatRoughness;
	rough.times  = { 0.0f, 1.0f };
	rough.values = { 0.2f, 0.8f };
	clip.channels = { pos, rough };

	Seq::View view;
	view.curves   = true;
	view.playhead = 1.0f;
	view.trackSel = 0;
	view.keySel   = 1;
	Seq::Result res;

	const he_ui::Image img = shoot("sequencer_curves", W, H, 3, [&](int) {
		ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
		ImGui::SetNextWindowSize(ImVec2(float(W), float(H)));
		ImGui::Begin("Sequencer", nullptr,
		             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
		             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
		res = Seq::draw(clip, view, ImVec2(0.0f, 0.0f));
		ImGui::End();
	});
	REQUIRE(img.valid());
	CHECK(img.inkedPixels(kBgR, kBgG, kBgB) > 20000);

	// The axis the strip reports is the track's own range with its margin.
	float lo = 0.0f, hi = 0.0f;
	Seq::valueRange(pos, lo, hi);
	CHECK(res.valueLo == doctest::Approx(lo));
	CHECK(res.valueHi == doctest::Approx(hi));
	CHECK(res.graphH > 40.0f);

	// Halfway along the last segment — 1.25 s, value 2 — the curve passes in
	// the transform group's blue. A pixel there is blue; one thirty pixels
	// below it is graph floor.
	const HE::Ed::UITimelineView tv{ res.laneX, res.laneW, clip.duration, view.zoom, view.scroll };
	const Seq::ValueAxis axis{ res.graphTop, res.graphH, res.valueLo, res.valueHi };
	const int px = int(std::lround(tv.xOf(1.25f)));
	const int py = int(std::lround(axis.yOf(2.0f)));
	std::uint8_t r, g, b, a;
	// The line is two pixels wide and anti-aliased; the brightest of a short
	// column is the line itself.
	int bestB = 0, bestR = 255;
	for (int dy = -2; dy <= 2; ++dy)
	{
		img.pixel(px, py + dy, r, g, b, a);
		if (int(b) > bestB) { bestB = int(b); bestR = int(r); }
	}
	CHECK(bestB > 180);
	CHECK(bestR < 170);
	img.pixel(px, py + 30, r, g, b, a);
	CHECK(int(b) < 90);
}

// ── The Cinematic tab's strip ────────────────────────────────────────────────
// Every kind of row at once: the Camera Cuts row with a blend ramp, an actor's
// group with a key row, a Visible step row and a clip section, a MISSING
// actor's group, and the Unbound group with an event state and a sound. The
// gestures are asserted in test_cinematic_timeline.cpp; this is the picture,
// and the two things on it that only a picture shows: the section bar is drawn
// where its seconds are, and the missing actor's name is red.
TEST_CASE("ui shot: cinematic strip with every kind of row")
{
	namespace Cin = HE::Ed::Cinematic;
	constexpr int W = 820, H = 300;
	Harness harness(W, H);

	SequenceAsset seq;
	seq.duration = 6.0f;
	Cin::addBinding(seq, "Hero", HE::UUID::generate());
	Cin::addBinding(seq, "ShotCam", HE::UUID::generate());
	Cin::addBinding(seq, "Door_North", HE::UUID::generate());
	SequenceTrack& cuts = seq.tracks[Cin::addTrack(seq, SequenceTrackKind::CameraCut, kSequenceNoBinding)];
	Cin::insertCut(cuts, 0.5f, 1);
	const int c2 = Cin::insertCut(cuts, 3.0f, kSequenceNoBinding);
	cuts.cuts[0].blendIn = 1.0f;
	(void)c2;
	int t = Cin::addPropertyTrack(seq, 0, PropTarget::PosX, 0.0f);
	HE::Ed::Sequencer::insertKey(seq.tracks[t].channel, 2.0f, 3.0f);
	HE::Ed::Sequencer::insertKey(seq.tracks[t].channel, 4.5f, 1.0f);
	t = Cin::addPropertyTrack(seq, 0, PropTarget::Visible, 1.0f);
	HE::Ed::Sequencer::insertKey(seq.tracks[t].channel, 2.5f, 0.0f);
	HE::Ed::Sequencer::insertKey(seq.tracks[t].channel, 4.0f, 1.0f);
	const HE::UUID walk = HE::UUID::generate();
	const int skel = Cin::addTrack(seq, SequenceTrackKind::Skeletal, 0);
	Cin::insertSection(seq.tracks[skel], 1.0f, 3.0f, walk);
	Cin::addPropertyTrack(seq, 2, PropTarget::RotY, 0.0f);
	t = Cin::addTrack(seq, SequenceTrackKind::Event, kSequenceNoBinding);
	const int e = Cin::insertEvent(seq.tracks[t], 2.0f, "OpenGate");
	seq.tracks[t].events[e].duration = 1.0f;
	t = Cin::addTrack(seq, SequenceTrackKind::Audio, kSequenceNoBinding);
	Cin::insertSound(seq.tracks[t], 0.0f, HE::UUID::generate());

	Cin::Labels labels;
	labels.missing = { false, false, true };
	labels.camera  = { false, true, false };
	labels.assetName = [&](HE::UUID id) { return id == walk ? std::string("Walk_Fwd") : std::string("Theme_Intro"); };

	Cin::View view;
	view.playhead = 2.2f;
	view.trackSel = skel;
	view.itemSel  = 0;
	Cin::Result res;

	const he_ui::Image img = shoot("cinematic_strip", W, H, 3, [&](int) {
		ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
		ImGui::SetNextWindowSize(ImVec2(float(W), float(H)));
		ImGui::Begin("Cinematic", nullptr,
		             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
		             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
		res = Cin::draw(seq, view, ImVec2(0.0f, 0.0f), labels);
		ImGui::End();
	});
	REQUIRE(img.valid());
	CHECK(img.inkedPixels(kBgR, kBgG, kBgB) > 40000);

	const std::vector<Cin::Row> rows = Cin::buildRows(seq, view);
	// Cuts; Hero + PosX, Visible, Skeletal; ShotCam; Door_North + RotY;
	// Unbound + Events, Sound.
	REQUIRE(rows.size() == 11);
	const Cin::Metrics& M = Cin::metrics();
	const HE::Ed::UITimelineView tv{ res.laneX, res.laneW, seq.duration, view.zoom, view.scroll };
	std::uint8_t r, g, b, a;

	// The section bar (row 4) at 3.5 s — inside [1, 4], clear of its label and
	// of the playhead — is the section blue; at 5 s the same row is lane.
	const int barY = int(res.rowsTop + M.rowH * 4.5f);
	img.pixel(int(std::lround(tv.xOf(3.5f))), barY, r, g, b, a);
	CHECK(int(b) > 170);
	CHECK(int(r) < 140);
	img.pixel(int(std::lround(tv.xOf(5.0f))), barY, r, g, b, a);
	CHECK(int(b) < 90);

	// Door_North (row 6) is missing: its name column holds red text.
	int reddest = 0;
	for (int y = int(res.rowsTop + M.rowH * 6.0f); y < int(res.rowsTop + M.rowH * 7.0f); ++y)
		for (int x = 0; x < int(M.nameW); ++x)
		{
			img.pixel(x, y, r, g, b, a);
			if (int(r) > 180 && int(g) < 130 && int(b) < 130) ++reddest;
		}
	CHECK(reddest > 10);
}

// ── The Audio Editor's waveform ──────────────────────────────────────────────
// The hit tests and the arithmetic are asserted in test_audio_waveform_view.cpp;
// what only a picture shows is that the pieces land where the View says: the
// selection tints exactly its frames and nothing beside it, the playhead's
// warm line stands at its frame, both lanes of a stereo clip draw, and the
// overview strip and the readout under the canvas are there at all.
TEST_CASE("ui shot: audio waveform with a selection and a playhead")
{
	namespace AW = HE::Ed::AudioWave;
	constexpr int W = 960, H = 330;
	constexpr float canvasH = 250.0f;
	Harness harness(W, H);

	// Three seconds of stereo at 48 kHz: a tone that swells and fades on the
	// left, a faster, quieter one on the right — two lanes that look different.
	const int    rate   = 48000;
	const size_t frames = size_t(rate) * 3;
	std::vector<int16_t> pcm(frames * 2);
	for (size_t f = 0; f < frames; ++f)
	{
		const double t   = double(f) / rate;
		const double env = std::sin(3.14159265 * t / 3.0);
		pcm[f * 2 + 0] = int16_t(std::lround(28000.0 * env * std::sin(2.0 * 3.14159265 * 110.0 * t)));
		pcm[f * 2 + 1] = int16_t(std::lround(12000.0 * std::sin(2.0 * 3.14159265 * 330.0 * t)));
	}
	AW::Clip clip;
	clip.samples = pcm.data(); clip.frames = frames; clip.channels = 2; clip.sampleRate = rate;
	const AW::Peaks peaks = AW::buildPeaks(clip);

	AW::View view;
	AW::select(view, size_t(rate * 0.75), size_t(rate * 1.5), frames);
	view.playhead = size_t(rate * 2.25);

	const he_ui::Image img = shoot("audio_waveform", W, H, 3, [&](int) {
		ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
		ImGui::SetNextWindowSize(ImVec2(float(W), float(H)));
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
		ImGui::Begin("Audio", nullptr,
		             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
		             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
		ImGui::PopStyleVar();
		AW::draw(clip, peaks, view, ImVec2(float(W), canvasH), false);
		const std::string where = AW::readout(view, clip, 0.5 * rate);
		ImGui::TextUnformatted(where.c_str());
		ImGui::TextDisabled("%s long  |  drag the waveform to select, click to place the playhead",
		                    AW::formatTime(clip.seconds()).c_str());
		ImGui::End();
	});
	REQUIRE(img.valid());
	CHECK(img.inkedPixels(kBgR, kBgG, kBgB) > 40000);

	// Fitted: 3 s over 960 px is 150 frames a pixel, so the selection runs from
	// x = 240 to x = 480 and the playhead stands at x = 720.
	REQUIRE(view.framesPerPx == doctest::Approx(150.0));
	const AW::Metrics& M = AW::metrics();
	const int nearTop = int(M.rulerH) + 3;   // above the loudest sample of lane one
	std::uint8_t r, g, b, a;
	img.pixel(360, nearTop, r, g, b, a);     // inside the selection
	CHECK(int(b) > int(r) + 25);
	img.pixel(120, nearTop, r, g, b, a);     // beside it: canvas background
	CHECK(int(b) < 40);
	img.pixel(600, nearTop, r, g, b, a);     // and past its end
	CHECK(int(b) < 40);

	// The playhead: bright warm at its x, dark a dozen pixels on.
	const int laneMid = int(M.rulerH + (canvasH - M.rulerH - M.overviewH - 4.0f) * 0.25f) + 30;
	img.pixel(720, laneMid, r, g, b, a);
	CHECK(int(r) > 180);
	CHECK(int(r) > int(b) + 60);
	img.pixel(732, nearTop, r, g, b, a);
	CHECK(int(r) < 90);

	// Lane two draws too: there is waveform ink across its centre line.
	const float lanesBottom = canvasH - M.overviewH - 4.0f;
	const int   lane2Mid    = int(M.rulerH + (lanesBottom - M.rulerH) * 0.75f);
	int waveInk = 0;
	for (int x = 0; x < W; x += 3)
	{
		img.pixel(x, lane2Mid - 6, r, g, b, a);
		if (int(b) > 150) ++waveInk;
	}
	CHECK(waveInk > 100);
}

// The trim (Thema 168, step 3): what does not play is shaded over the samples,
// so they stay visible but read as cut away; a warm line marks each end, and
// the overview strip shades the same frames.
TEST_CASE("ui shot: audio waveform with a trim")
{
	namespace AW = HE::Ed::AudioWave;
	constexpr int W = 960, H = 330;
	constexpr float canvasH = 250.0f;
	Harness harness(W, H);

	// Three seconds of a steady stereo tone: the same ink everywhere, so any
	// difference between inside and outside the trim is the shading.
	const int    rate   = 48000;
	const size_t frames = size_t(rate) * 3;
	std::vector<int16_t> pcm(frames * 2);
	for (size_t f = 0; f < frames; ++f)
	{
		const double t = double(f) / rate;
		pcm[f * 2 + 0] = int16_t(std::lround(24000.0 * std::sin(2.0 * 3.14159265 * 110.0 * t)));
		pcm[f * 2 + 1] = int16_t(std::lround(12000.0 * std::sin(2.0 * 3.14159265 * 330.0 * t)));
	}
	AW::Clip clip;
	clip.samples = pcm.data(); clip.frames = frames; clip.channels = 2; clip.sampleRate = rate;
	const AW::Peaks peaks = AW::buildPeaks(clip);

	// Trimmed to [0.6 s, 2.4 s): fitted at 150 frames a pixel, x = 192 to 768.
	AW::View view;
	view.trimBegin = size_t(rate * 0.6);
	view.trimEnd   = size_t(rate * 2.4);
	// The playhead away from both ends, so the warm lines checked below are the trim's.
	view.playhead  = size_t(rate * 1.5);

	const he_ui::Image img = shoot("audio_waveform_trim", W, H, 3, [&](int) {
		ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
		ImGui::SetNextWindowSize(ImVec2(float(W), float(H)));
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
		ImGui::Begin("Audio", nullptr,
		             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
		             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
		ImGui::PopStyleVar();
		AW::draw(clip, peaks, view, ImVec2(float(W), canvasH), false);
		const std::string where = AW::readout(view, clip, -1.0);
		ImGui::TextUnformatted(where.c_str());
		ImGui::End();
	});
	REQUIRE(img.valid());
	REQUIRE(view.framesPerPx == doctest::Approx(150.0));

	// The same tone inside and outside: bright wave ink inside the trim, the
	// shaded (dark) version of it outside, on both sides.
	const AW::Metrics& M = AW::metrics();
	const float lanesBottom = canvasH - M.overviewH - 4.0f;
	const int   lane2Mid    = int(M.rulerH + (lanesBottom - M.rulerH) * 0.75f);
	std::uint8_t r, g, b, a;
	auto inkIn = [&](int x0, int x1)
	{
		int n = 0;
		for (int x = x0; x < x1; x += 2)
		{
			img.pixel(x, lane2Mid - 4, r, g, b, a);
			if (int(b) > 150) ++n;
		}
		return n;
	};
	CHECK(inkIn(220, 740) > 200);   // inside: the wave reads as it always did
	CHECK(inkIn(0, 180) == 0);      // before the trim: shaded
	CHECK(inkIn(780, W) == 0);      // after it: shaded
	// …but still there: the shaded columns are not plain background.
	img.pixel(90, lane2Mid - 4, r, g, b, a);
	CHECK(int(b) > int(kBgB) + 20);

	// The trim's ends are warm lines.
	const int nearTop = int(M.rulerH) + 3;
	for (int x : { 192, 768 })
	{
		img.pixel(x, nearTop, r, g, b, a);
		CHECK(int(r) > 180);
		CHECK(int(r) > int(b) + 60);
	}

	// The overview strip shades the same frames.
	const int overMid = int(canvasH - M.overviewH * 0.5f) - 2;
	auto overInk = [&](int x0, int x1)
	{
		int n = 0;
		for (int x = x0; x < x1; x += 2)
		{
			img.pixel(x, overMid, r, g, b, a);
			if (int(b) > 100) ++n;
		}
		return n;
	};
	CHECK(overInk(220, 740) > overInk(0, 180) * 4 + 10);
}

// The volume curve (Thema 168, step 4), in curve mode: a yellow line on the dB
// axis over the waveform, at the height its gain says, with the scale's lines,
// the points as handles and the gain of the point in hand written beside it.
TEST_CASE("ui shot: audio waveform with a volume curve being edited")
{
	namespace AW = HE::Ed::AudioWave;
	constexpr int W = 960, H = 330;
	constexpr float canvasH = 250.0f;
	Harness harness(W, H);

	const int    rate   = 48000;
	const size_t frames = size_t(rate) * 3;
	std::vector<int16_t> pcm(frames * 2);
	for (size_t f = 0; f < frames; ++f)
	{
		const double t = double(f) / rate;
		pcm[f * 2 + 0] = int16_t(std::lround(20000.0 * std::sin(2.0 * 3.14159265 * 110.0 * t)));
		pcm[f * 2 + 1] = int16_t(std::lround(10000.0 * std::sin(2.0 * 3.14159265 * 330.0 * t)));
	}
	AW::Clip clip;
	clip.samples = pcm.data(); clip.frames = frames; clip.channels = 2; clip.sampleRate = rate;
	const AW::Peaks peaks = AW::buildPeaks(clip);

	// A smooth fade in over the first half second, unity to 1.5 s, a straight
	// line down to -12 dB at 2.5 s. Fitted at 150 frames a pixel: 320 px a second.
	HE::AudioEnvelope curve;
	curve.points = { { 0.0, 0.0f,  HE::AudioCurveInterp::Smooth },
	                 { 0.5, 1.0f,  HE::AudioCurveInterp::Linear },
	                 { 1.5, 1.0f,  HE::AudioCurveInterp::Linear },
	                 { 2.5, 0.25f, HE::AudioCurveInterp::Linear } };
	AW::View view;
	view.curveMode    = true;
	view.curveSel     = 2;   // the point at 1.5 s, selected and in hand: its label shows
	view.curveDragIdx = 2;
	view.playhead     = size_t(rate * 2.5);   // x = 800, clear of every column checked below

	std::string where;
	const he_ui::Image img = shoot("audio_waveform_curve", W, H, 3, [&](int) {
		ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
		ImGui::SetNextWindowSize(ImVec2(float(W), float(H)));
		ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
		ImGui::Begin("Audio", nullptr,
		             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
		             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
		ImGui::PopStyleVar();
		AW::draw(clip, peaks, view, ImVec2(float(W), canvasH), false, &curve, true);
		where = AW::readout(view, clip, -1.0, &curve);
		ImGui::TextUnformatted(where.c_str());
		ImGui::TextDisabled("curve: click to add a point, drag to move it, right-click to remove it");
		ImGui::End();
	});
	REQUIRE(img.valid());
	REQUIRE(view.framesPerPx == doctest::Approx(150.0));
	CHECK(where.find("Curve -12.0 dB (x0.25) at the playhead") != std::string::npos);
	CHECK(curve.points.size() == 4);   // drawing edits nothing

	const AW::Metrics& M = AW::metrics();
	const float lanesBottom = canvasH - M.overviewH - 4.0f;
	const float lanesH      = lanesBottom - M.rulerH;
	auto yOf = [&](float g) { return int(std::lround(lanesBottom - AW::curveFracOfGain(g) * lanesH)); };
	std::uint8_t r, g, b, a;
	auto yellow = [&](int x, int y)
	{
		img.pixel(x, y, r, g, b, a);
		return int(r) > 200 && int(g) > 160 && int(b) < 140;
	};
	// The curve's yellow in a column, within a couple of pixels of where its gain says.
	auto curveNear = [&](int x, int y)
	{
		for (int dy = -2; dy <= 2; ++dy)
			if (yellow(x, y + dy)) return true;
		return false;
	};
	CHECK(curveNear(320, yOf(1.0f)));                  // 1.0 s: unity
	CHECK(curveNear(640, yOf(curve.evalGain(2.0))));   // 2.0 s: halfway down the straight line
	CHECK(curveNear(880, yOf(0.25f)));                 // 2.75 s, past the last point: it holds -12 dB
	CHECK(curveNear(80, yOf(curve.evalGain(0.25))));   // in the fade-in
	// … and not at unity where it is not: at 2.4 s the curve is well below 0 dB.
	CHECK_FALSE(curveNear(768, yOf(1.0f)));

	// The handle of the point in hand (x = 480) stands out bright, and its
	// label sits beside it, right of the point, on a dark plate.
	img.pixel(480, yOf(1.0f), r, g, b, a);
	CHECK(int(r) > 230);
	CHECK(int(b) > 150);   // the selected handle is pale, not the curve's yellow
	int labelInk = 0;
	for (int x = 492; x < 640; ++x)
		for (int y = yOf(1.0f) - 26; y < yOf(1.0f) - 6; ++y)
		{
			img.pixel(x, y, r, g, b, a);
			if (int(r) > 200 && int(g) > 190) ++labelInk;
		}
	CHECK(labelInk > 30);
}

// The Audio Editor's mix controls (Thema 168, step 5): the "Mixer bus"
// section of the left column with a bus the project no longer has — shown as
// missing, in orange, with the sentence that the clip plays on Master — and
// the EQ pane under the waveform with three bands, on a 32 kHz clip so the
// part above its Nyquist is shaded. The curve is checked where its response
// says it is: on the bell's centre, on the shelf, and flat in between.
TEST_CASE("ui shot: audio editor bus dropdown with a missing bus, and an EQ")
{
	namespace AM = HE::Ed::AudioMix;
	constexpr int W = 1240, H = 330;
	constexpr float leftW = 290.0f;
	Harness harness(W, H);

	HE::AudioBusConfig buses;   // what the mixer has: "Ambience" was removed
	buses.add("Music"); buses.add("SFX"); buses.add("Voice");
	std::string assetBus = "Ambience";

	HE::AudioEq eq;
	auto band = [](HE::AudioEqBandType t, float f, float g, float q) {
		HE::AudioEqBand b; b.type = t; b.freqHz = f; b.gainDb = g; b.q = q; return b;
	};
	eq.bands = { band(HE::AudioEqBandType::HighPass, 40.0f, 0.0f, 0.7071f),
	             band(HE::AudioEqBandType::Peak, 900.0f, 9.0f, 1.2f),
	             band(HE::AudioEqBandType::HighShelf, 6000.0f, -8.0f, 0.7071f) };
	const double rate = 32000.0;
	AM::EqView view;
	view.selBand = 2;   // the shelf: its handle sits off the curve, the bell's stays green

	AM::BusChoice choice;
	AM::EqResult  res;
	const he_ui::Image img = shoot("audio_editor_bus_eq", W, H, 3, [&](int) {
		ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
		ImGui::SetNextWindowSize(ImVec2(float(W), float(H)));
		ImGui::Begin("Audio", nullptr,
		             ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
		             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
		ImGui::BeginChild("##left", ImVec2(leftW, 0.0f), true);
		ImGui::PushTextWrapPos(0.0f);
		ImGui::SeparatorText("Mixer bus");
		ImGui::SetNextItemWidth(-FLT_MIN);
		AM::drawBusCombo(&buses, assetBus, true);
		choice = AM::busChoice(&buses, assetBus);
		if (choice.missing)
			ImGui::TextColored(ImVec4(1.0f, 0.62f, 0.38f, 1.0f), "%s", choice.hint.c_str());
		ImGui::PopTextWrapPos();
		ImGui::EndChild();
		ImGui::SameLine();
		ImGui::BeginChild("##right", ImVec2(0.0f, 0.0f), true);
		ImGui::SeparatorText("EQ");
		res = AM::drawEq(eq, view, rate, ImVec2(ImGui::GetContentRegionAvail().x,
		                                        ImGui::GetContentRegionAvail().y), true);
		ImGui::EndChild();
		ImGui::End();
	});
	REQUIRE(img.valid());
	CHECK(choice.missing);
	CHECK(choice.preview == "Ambience (missing)");
	CHECK(choice.hint.find("plays on Master") != std::string::npos);
	CHECK(assetBus == "Ambience");   // drawing changes nothing
	CHECK_FALSE(res.edited);
	REQUIRE(res.graphSize.x > 400.0f);

	std::uint8_t r, g, b, a;
	// The combo's closed text is orange: count warm pixels in its row.
	int orange = 0;
	for (int x = 12; x < int(leftW) - 12; ++x)
		for (int y = 50; y < 80; ++y)   // the combo's row, above the orange hint
		{
			img.pixel(x, y, r, g, b, a);
			if (int(r) > 200 && int(g) > 110 && int(g) < 190 && int(b) < 120) ++orange;
		}
	CHECK(orange > 40);

	// The curve's green within a few pixels of where the response puts it.
	const float gx = res.graphMin.x, gy = res.graphMin.y, gw = res.graphSize.x, gh = res.graphSize.y;
	auto green = [&](int x, int y) {
		img.pixel(x, y, r, g, b, a);
		return int(g) > 190 && int(r) > 90 && int(r) < 170 && int(b) > 120 && int(b) < 200;
	};
	auto curveNear = [&](double f, double db) {
		const int x = int(std::lround(gx + AM::xOfFreq(f, gw)));
		const int y = int(std::lround(gy + AM::yOfDb(db, gh)));
		for (int dy = -3; dy <= 3; ++dy)
			if (green(x, y + dy)) return true;
		return false;
	};
	for (const double f : { 900.0, 250.0, 9000.0 })
	{
		CAPTURE(f);
		CHECK(curveNear(f, eq.responseDb(f, rate)));
	}
	CHECK(eq.responseDb(900.0, rate) > 8.0);    // so the three points are not one flat line
	CHECK(eq.responseDb(9000.0, rate) < -6.0);
	CHECK_FALSE(curveNear(900.0, 0.0));         // negative control: not on the 0 dB line at the bell

	// Above 16 kHz (the clip's Nyquist) the graph is shaded darker than below.
	auto lum = [&](int x, int y) { img.pixel(x, y, r, g, b, a); return int(r) + int(g) + int(b); };
	const int yMid = int(gy + gh * 0.85f);
	CHECK(lum(int(gx + AM::xOfFreq(18000.0, gw)), yMid) < lum(int(gx + AM::xOfFreq(12000.0, gw)), yMid));
}

// ── The tour's card keeps off the panel it points at ─────────────────────────
// The tutorial card floats over the docked editor, and with the editor's default
// layout and the card's default bottom-right spot it lay squarely on Details and
// on the Content Browser — the two panels a third of the tour points at. These
// scenes put the editor's real dock layout (BuildDefaultDockLayout's fractions)
// under the card, take the target panel from a real step of the curriculum, and
// run the same Spotlight::KeepClear the tour runs. One case per side of the
// editor: left (Quick Settings), right top (World Outliner), right bottom
// (Details), bottom (Content Browser), and a floating window at the top (the
// Performance Profiler, which opens wherever the user left it).
//
//     HE_UI_DUMP_DIR=/tmp/ui ./he_tests -tc="*tutorial card*"
//
// writes a before/after pair per side: "-before" is the card where it was, with
// KeepClear switched off, "-after" the same scene after it has had time to
// glide. The pulsing outline is in both, so the picture says which panel it is.
namespace
{
	constexpr int   kEdW = 1600, kEdH = 900;
	constexpr float kCardW = 430.0f, kCardH = 340.0f;

	// The tour's own default, TutorialPanel::render's FirstUseEver position.
	ImVec2 tourDefaultCardPos()
	{
		const ImGuiViewport* vp = ImGui::GetMainViewport();
		return ImVec2(vp->WorkPos.x + vp->WorkSize.x - 450.0f,
		              vp->WorkPos.y + vp->WorkSize.y - 380.0f);
	}

	// A step of the real curriculum whose outline names `panel`, so each case is
	// about a step the user actually meets rather than a made-up window name.
	const HE::tut::Step* stepPointingAt(std::string_view panel)
	{
		for (int c = 0; c < HE::tut::chapterCount(); ++c)
		{
			const HE::tut::Chapter& ch = HE::tut::chapters()[c];
			for (int s = 0; s < ch.stepCount; ++s)
				if (std::string_view(ch.steps[s].focusWindow) == panel) return &ch.steps[s];
		}
		return nullptr;
	}

	std::vector<std::string> panelsOf(const HE::tut::Step& step)
	{
		std::vector<std::string> out;
		for (int i = 0; i < HE::tut::listEntryCount(step.focusWindow); ++i)
			out.emplace_back(HE::tut::listEntry(step.focusWindow, i));
		return out;
	}

	struct CardScene
	{
		const HE::tut::Step* step     = nullptr;
		ImVec2               cardFrom = ImVec2(0.0f, 0.0f); // where the card starts
		// …or the tour's default spot, which can only be computed inside a frame.
		bool                 fromTourDefault = false;
		bool                 avoid    = true;               // KeepClear on?
		HE::Ed::Spotlight::KeepClear keep;

		// One frame of the editor: the dockspace with its default layout, the
		// docked panels, the floating Profiler, the card, the outline.
		void frame(int i)
		{
			const ImGuiViewport* vp = ImGui::GetMainViewport();
			const ImGuiID dockId = ImGui::GetID("HeTutorialCardDock");
			if (i == 0)
			{
				// EditorUI.cpp, BuildDefaultDockLayout — same splits, same order.
				ImGui::DockBuilderRemoveNode(dockId);
				ImGui::DockBuilderAddNode(dockId,
					ImGuiDockNodeFlags_DockSpace | ImGuiDockNodeFlags_PassthruCentralNode);
				ImGui::DockBuilderSetNodeSize(dockId, vp->WorkSize);
				ImGuiID dockMain = dockId;
				ImGuiID dockLeft  = ImGui::DockBuilderSplitNode(dockMain, ImGuiDir_Left,  0.18f, nullptr, &dockMain);
				ImGuiID dockRight = ImGui::DockBuilderSplitNode(dockMain, ImGuiDir_Right, 0.26f, nullptr, &dockMain);
				ImGuiID dockDown  = ImGui::DockBuilderSplitNode(dockMain, ImGuiDir_Down,  0.33f, nullptr, &dockMain);
				ImGuiID dockRightBottom =
					ImGui::DockBuilderSplitNode(dockRight, ImGuiDir_Down, 0.50f, nullptr, &dockRight);
				ImGui::DockBuilderDockWindow("Quick Settings",  dockLeft);
				ImGui::DockBuilderDockWindow("World Outliner",  dockRight);
				ImGui::DockBuilderDockWindow("Details",         dockRightBottom);
				ImGui::DockBuilderDockWindow("Content Browser", dockDown);
				ImGui::DockBuilderDockWindow("Scene",           dockMain);
				ImGui::DockBuilderFinish(dockId);
			}
			ImGui::DockSpaceOverViewport(dockId, vp, ImGuiDockNodeFlags_PassthruCentralNode);

			for (const char* name : { "Quick Settings", "World Outliner", "Details",
			                          "Content Browser", "Scene" })
			{
				ImGui::Begin(name);
				ImGui::TextUnformatted(name);
				ImGui::End();
			}
			// Floating, along the top edge — the side nothing docks to by default.
			ImGui::SetNextWindowPos(ImVec2(vp->WorkPos.x + 420.0f, vp->WorkPos.y + 30.0f), ImGuiCond_Always);
			ImGui::SetNextWindowSize(ImVec2(620.0f, 260.0f), ImGuiCond_Always);
			ImGui::Begin("Performance Profiler", nullptr, ImGuiWindowFlags_NoDocking);
			ImGui::TextUnformatted("Performance Profiler");
			ImGui::End();

			// The card, set up the way TutorialPanel::render sets it up.
			ImGui::SetNextWindowSize(ImVec2(kCardW, kCardH), ImGuiCond_FirstUseEver);
			ImGui::SetNextWindowPos(fromTourDefault ? tourDefaultCardPos() : cardFrom,
			                        ImGuiCond_FirstUseEver);
			if (avoid) keep.update("Tutorial", panelsOf(*step), ImGui::GetIO().DeltaTime);
			ImGui::Begin("Tutorial", nullptr, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse);
			EditorWidgets::clampCurrentWindowToEditorWindow();
			ImGui::TextWrapped("%s", step->title);
			ImGui::End();

			for (const std::string& p : panelsOf(*step))
				HE::Ed::Spotlight::outline(p.c_str(), float(i) / 60.0f);
		}
	};

	// The card's rect in the frame just drawn.
	HE::Ed::Spotlight::Box cardBox()
	{
		ImGuiWindow* w = ImGui::FindWindowByName("Tutorial");
		REQUIRE(w != nullptr);
		return { w->Pos, ImVec2(w->Pos.x + w->Size.x, w->Pos.y + w->Size.y) };
	}

	float coveredByCard(const std::vector<std::string>& panels)
	{
		std::vector<HE::Ed::Spotlight::Box> boxes;
		for (const std::string& p : panels)
		{
			ImVec2 pos, size;
			if (HE::Ed::Spotlight::panelRect(p.c_str(), pos, size))
				boxes.push_back({ pos, ImVec2(pos.x + size.x, pos.y + size.y) });
		}
		const HE::Ed::Spotlight::Box c = cardBox();
		return HE::Ed::Spotlight::coveredArea(c.min, ImVec2(c.max.x - c.min.x, c.max.y - c.min.y), boxes);
	}

	enum class From { TourDefault, OnTarget };

	// Before (KeepClear off) and after (on) for the step outlining `panel`.
	// Returns how much of the panel the card covers in each.
	std::pair<float, float> shootCardCase(const char* side, const char* panel, From from)
	{
		const HE::tut::Step* step = stepPointingAt(panel);
		INFO("panel: " << std::string(panel));
		REQUIRE(step != nullptr);
		const std::vector<std::string> panels = panelsOf(*step);

		// Where the card starts. Both spots are measured inside a laid-out frame:
		// the viewport's work area is all zeroes until the first NewFrame, and
		// "on the target" needs the real panel rect.
		ImVec2 at;
		{
			Harness h(kEdW, kEdH);
			ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_DockingEnable;
			CardScene probe;
			probe.step  = step;
			probe.avoid = false;
			for (int i = 0; i < 2; ++i) { ImGui::NewFrame(); probe.frame(i); ImGui::EndFrame(); }
			at = tourDefaultCardPos();
			if (from == From::OnTarget)
			{
				ImVec2 pos, size;
				REQUIRE(HE::Ed::Spotlight::panelRect(panels.front().c_str(), pos, size));
				at = ImVec2(pos.x + size.x * 0.5f - kCardW * 0.5f, pos.y + size.y * 0.5f - kCardH * 0.5f);
			}
		}

		float before = 0.0f, after = 0.0f;
		for (const bool avoid : { false, true })
		{
			// A fresh context per run, so the card's FirstUseEver lands where asked.
			Harness h(kEdW, kEdH);
			ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_DockingEnable;
			CardScene scene;
			scene.step     = step;
			scene.avoid    = avoid;
			scene.cardFrom = at;

			const std::string name = std::string("tutorial-card-") + side + (avoid ? "-after" : "-before");
			// 90 frames is a second and a half at 60 Hz: the glide is done in
			// about half of that.
			shoot(name.c_str(), kEdW, kEdH, avoid ? 90 : 3, [&](int i) { scene.frame(i); });
			(avoid ? after : before) = coveredByCard(panels);
			if (avoid) CHECK_FALSE(scene.keep.gliding());

			// Still a whole card inside the editor window, and still pointing:
			// stepping aside must not cost the outline.
			const HE::Ed::Spotlight::Box c = cardBox();
			CHECK(c.min.x >= 0.0f);
			CHECK(c.min.y >= 0.0f);
			CHECK(c.max.x <= float(kEdW));
			CHECK(c.max.y <= float(kEdH));
			CHECK(HE::Ed::Spotlight::outline(panels.front().c_str(), 0.0f));
		}
		return { before, after };
	}
} // namespace

TEST_CASE("ui shot: the tutorial card steps off the panel its step points at")
{
	struct Case { const char* side; const char* panel; From from; };
	// Details and the Content Browser from the tour's own default spot — the
	// layout the bug was seen in. The others from on top of the panel, which is
	// where a card the user parked in an earlier step can be.
	const Case cases[] = {
		{ "right-bottom", "Details",              From::TourDefault },
		{ "bottom",       "Content Browser",      From::TourDefault },
		{ "left",         "Quick Settings",       From::OnTarget },
		{ "right-top",    "World Outliner",       From::OnTarget },
		{ "top",          "Performance Profiler", From::OnTarget },
	};
	for (const Case& c : cases)
	{
		INFO("side: " << std::string(c.side));
		const auto [before, after] = shootCardCase(c.side, c.panel, c.from);
		CHECK(before > 0.0f);   // without KeepClear the card does cover it
		CHECK(after == 0.0f);   // with it, not a pixel
	}
}

// The other half of stepping aside: not fighting the user. A card the user drags
// back onto the panel stays there for the rest of the step — a card that slides
// away from under the cursor every time it is let go is worse than the bug — and
// steps aside again once the next step begins (KeepClear::reset, which the tour
// calls from gotoCursor).
TEST_CASE("ui shot: a tutorial card the user dragged onto the panel stays until the next step")
{
	const HE::tut::Step* step = stepPointingAt("Details");
	REQUIRE(step != nullptr);
	const std::vector<std::string> panels = panelsOf(*step);

	Harness h(kEdW, kEdH);
	ImGuiIO& io = ImGui::GetIO();
	io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
	CardScene scene;
	scene.step     = step;
	scene.fromTourDefault = true;

	int frameNo = 0;
	const auto run = [&](int frames) {
		for (int i = 0; i < frames; ++i, ++frameNo)
		{
			ImGui::NewFrame();
			scene.frame(frameNo);
			ImGui::Render();
		}
	};

	run(90);
	REQUIRE(coveredByCard(panels) == 0.0f);   // stepped aside on its own

	// Grab the title bar and drag it to the middle of Details.
	ImVec2 dpos, dsize;
	REQUIRE(HE::Ed::Spotlight::panelRect("Details", dpos, dsize));
	const HE::Ed::Spotlight::Box c = cardBox();
	const ImVec2 grab(c.min.x + 80.0f, c.min.y + 8.0f);
	const ImVec2 drop(dpos.x + dsize.x * 0.5f - kCardW * 0.5f + 80.0f,
	                  dpos.y + dsize.y * 0.5f - kCardH * 0.5f + 8.0f);
	io.AddMousePosEvent(grab.x, grab.y);
	run(1);
	io.AddMouseButtonEvent(ImGuiMouseButton_Left, true);
	run(1);
	for (int s = 1; s <= 10; ++s)
	{
		const float t = float(s) / 10.0f;
		io.AddMousePosEvent(grab.x + (drop.x - grab.x) * t, grab.y + (drop.y - grab.y) * t);
		run(1);
	}
	io.AddMouseButtonEvent(ImGuiMouseButton_Left, false);
	run(1);
	io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);   // mouse away, nothing hovered
	run(60);

	CHECK(scene.keep.userMoved());
	const float parked = coveredByCard(panels);
	CHECK(parked > 0.0f);                       // where the user put it

	// The next step: the card is the tour's to place again.
	scene.keep.reset();
	run(90);
	CHECK(coveredByCard(panels) == 0.0f);
}

// ── Sign in with GitHub ──────────────────────────────────────────────────────
// The device-flow dialog's body (GitHubSignInView), the same function the
// editor draws in its own popup and inline in the Clone and Report Issue
// dialogs. Three states a user actually sees: the code to type, the result,
// and a code that ran out.
namespace
{
	he_ui::Image shootSignIn(const char* name, const Harness& h,
	                         const GitHubSignInView::View& view)
	{
		constexpr int W = 560, H = 420;
		GitHubSignInView::Fonts fonts;
		fonts.heading = h.heading;
		return shoot(name, W, H, 3, [&](int) {
			ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f));
			ImGui::SetNextWindowSize(ImVec2(W - 20.0f, H - 20.0f));
			ImGui::Begin("Sign in with GitHub", nullptr,
			             ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
			             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse);
			{
				// Braces: the guard must pop before End(), on this window.
				EditorWidgets::WrapText wrap;
				GitHubSignInView::drawBody(view, fonts);
			}
			ImGui::End();
		});
	}

	// Pixels of the "success" green the body uses for "Signed in" / "Copied".
	int greenPixels(const he_ui::Image& img)
	{
		int n = 0;
		std::uint8_t r, g, b, a;
		for (int y = 0; y < img.height; ++y)
			for (int x = 0; x < img.width; ++x)
			{
				img.pixel(x, y, r, g, b, a);
				if (int(g) > 170 && int(r) < 175 && int(b) < 175 && int(g) - int(r) > 40) ++n;
			}
		return n;
	}

	// Light text: the body text and the heading-coloured code, not the dim hints.
	int brightPixels(const he_ui::Image& img)
	{
		int n = 0;
		std::uint8_t r, g, b, a;
		for (int y = 0; y < img.height; ++y)
			for (int x = 0; x < img.width; ++x)
			{
				img.pixel(x, y, r, g, b, a);
				if (int(r) > 200 && int(g) > 180 && int(b) > 120) ++n;
			}
		return n;
	}
} // namespace

TEST_CASE("GitHub sign-in: the countdown reads as minutes and seconds")
{
	CHECK(GitHubSignInView::formatCountdown(845) == "14:05");
	CHECK(GitHubSignInView::formatCountdown(9) == "0:09");
	CHECK(GitHubSignInView::formatCountdown(0) == "0:00");
	CHECK(GitHubSignInView::formatCountdown(-3) == "0:00");
}

TEST_CASE("ui shot: GitHub sign-in shows the code large, with its countdown")
{
	Harness harness(560, 420);

	GitHubSignInView::View v;
	v.phase           = GitHubSignInView::Phase::WaitingForUser;
	v.userCode        = "WDJB-MJHT";
	v.verificationUri = "https://github.com/login/device";
	v.secondsLeft     = 845;
	v.copied          = true;
	const he_ui::Image withCode = shootSignIn("github-signin-code", harness, v);
	REQUIRE(withCode.valid());

	// Negative control: the same screen with no code in the box. The difference
	// in bright text pixels is the code's own — large glyphs, so a lot of them.
	// A code drawn in the body font (or not at all) would leave a few hundred at
	// most. (Plain ink would not do: the window's own background counts as ink.)
	GitHubSignInView::View noCode = v;
	noCode.userCode.clear();
	const he_ui::Image without = shootSignIn("github-signin-nocode", harness, noCode);
	const int brightWith    = brightPixels(withCode);
	const int brightWithout = brightPixels(without);
	INFO("bright pixels with code " << brightWith << ", without " << brightWithout);
	CHECK(brightWithout > 500);   // the instructions are there either way
	CHECK(brightWith - brightWithout > 1000);   // ~1800 at 40 px in Roboto Condensed

	// "Copied." confirms the button press in green.
	CHECK(greenPixels(withCode) > 30);
	GitHubSignInView::View notCopied = v;
	notCopied.copied = false;
	CHECK(greenPixels(shootSignIn("github-signin-notcopied", harness, notCopied)) == 0);
}

TEST_CASE("ui shot: GitHub sign-in names the account once it is done")
{
	Harness harness(560, 420);

	GitHubSignInView::View v;
	v.phase = GitHubSignInView::Phase::SignedIn;
	v.login = "octocat";
	const he_ui::Image img = shootSignIn("github-signin-done", harness, v);
	REQUIRE(img.valid());
	CHECK(brightPixels(img) > 500);
	CHECK(greenPixels(img) > 100);

	// And a code that ran out offers a new one instead of a dead end.
	GitHubSignInView::View expired;
	expired.phase = GitHubSignInView::Phase::Expired;
	expired.error = "The sign-in code expired. Start again for a new one.";
	const he_ui::Image exp = shootSignIn("github-signin-expired", harness, expired);
	CHECK(brightPixels(exp) > 300);
	CHECK(greenPixels(exp) == 0);
}

// ── The console ──────────────────────────────────────────────────────────────
// The real panel body (ConsoleView), fed through the real sink: lines go in via
// HE_LOG, so what is drawn is what the editor would draw for the same log.
namespace
{
	// Logs one representative session. Trace/Debug are off for most categories by
	// default, so the verbosity is raised for the duration and put back after —
	// the log is process-global and other tests share it.
	struct ConsoleSession
	{
		ConsoleSession()
		{
			for (int i = 0; i < static_cast<int>(HE::Log::Cat::Count); ++i)
				saved[i] = HE::Log::verbosity(static_cast<HE::Log::Cat>(i));
			HE::Log::setVerbosity(HE::LogLevel::Trace);
			ConsoleView::resetForTest();
			ConsoleView::attachToEngineLog();
		}
		~ConsoleSession()
		{
			ConsoleView::detachFromEngineLog();
			ConsoleView::resetForTest();
			for (int i = 0; i < static_cast<int>(HE::Log::Cat::Count); ++i)
				HE::Log::setVerbosity(static_cast<HE::Log::Cat>(i), saved[i]);
		}
		HE::LogLevel saved[static_cast<int>(HE::Log::Cat::Count)] {};
	};

	void logSampleSession()
	{
		HE_LOG_INFO(Render,  "Metal device: Apple M5, 10 cores");
		HE_LOG_INFO(Physics, "Jolt initialised, 8 workers");
		HE_LOG_DEBUG(Shader, "Shader cache: 212 entries loaded");
		HE_LOG_TRACE(Asset,  "Resolved 'Content/Rock/rock_n.png' in 0.4 ms");
		HE_LOG_INFO(Script,  "mover: spawned 12 enemies");
		HE_LOG_WARN(Asset,   "Texture 'rock_n.png' is not square (1024x768)");
		HE_LOG_WARN(Script,  "mover:7: nil field 'speed'");
		for (int i = 0; i < 38; ++i)
			HE_LOG_ERROR(Lua, "mover:7: attempt to index a nil value (field 'target')");
		HE_LOG_ERROR(Shader, "Shader 'water.frag' failed to compile:\n"
		                     "  line 12: undeclared identifier 'foam'\n"
		                     "  line 30: no matching overload for 'mix'");
		HE_LOG_INFO(Net,     "Listening on UDP :7777");
		HE_LOG_CRIT(Core,    "Out of GPU memory while allocating 512 MB");
	}
}

TEST_CASE("ui shot: the console")
{
	constexpr int W = 880, H = 330;
	Harness harness(W, H);
	ConsoleSession session;
	logSampleSession();

	ConsoleView::Hooks hooks;
	hooks.codeFont = harness.body;
	hooks.goToLine = [](const std::string&, int, bool) {};

	auto scene = [&](int) {
		ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f));
		ImGui::SetNextWindowSize(ImVec2(W - 20.0f, H - 20.0f));
		ImGui::Begin("Console", nullptr,
		             ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
		             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse);
		ConsoleView::draw(hooks);
		ImGui::End();
		EditorWidgets::drawQueuedHelp();
	};

	const he_ui::Image img = shoot("console", W, H, 4, scene);
	REQUIRE(img.valid());
	const int ink = img.inkedPixels(kBgR, kBgG, kBgB);
	INFO("inked pixels: " << ink);
	CHECK(ink > 6000);
}

TEST_CASE("console: repeats fold into one row and the chips count occurrences")
{
	ConsoleSession session;
	logSampleSession();

	const ConsoleView::Stats s = ConsoleView::stats();
	// 38 identical errors are one row (the log folds them and says "(previous
	// message repeated 37 more times)", which the console reads as the row's
	// count instead of showing as a row of its own), the shader's three-line
	// message is three rows, and the rest is one row each.
	CHECK(s.rows == 13);
	CHECK(s.total == 50);
	CHECK(s.shown == 50);
	CHECK(s.byLevel[0] == 1);    // Trace
	CHECK(s.byLevel[1] == 1);    // Debug
	CHECK(s.byLevel[2] == 4);    // Info
	CHECK(s.byLevel[3] == 2);    // Warning
	CHECK(s.byLevel[4] == 41);   // Error: 38 + the shader's three rows
	CHECK(s.byLevel[5] == 1);    // Critical
}

TEST_CASE("console: the buffer is bounded and the counts follow the trim")
{
	ConsoleSession session;
	// More than the ring holds, all different so none folds.
	for (int i = 0; i < 5200; ++i)
		HE_LOG_INFO(Core, "distinct line %d", i);

	const ConsoleView::Stats s = ConsoleView::stats();
	CHECK(s.rows == 5000);
	// Recounted from what is left, not decremented from what was: the chip
	// would otherwise say 5200 over a list of 5000.
	CHECK(s.total == 5000);
	CHECK(s.byLevel[2] == 5000);
}

TEST_CASE("ui shot: a chip filters to its level, a second click brings the rest back")
{
	constexpr int W = 880, H = 330;
	Harness harness(W, H);
	ConsoleSession session;
	logSampleSession();

	ConsoleView::Hooks hooks;
	hooks.codeFont = harness.body;

	// Where the Error chip sits in a console this wide. Coarse on purpose: the
	// chip is ~60 px across, so a font change that moves it a few pixels still
	// lands inside it.
	constexpr float kErrorChipX = 548.0f, kToolbarY = 52.0f;

	ConsoleView::Stats solo, again;
	bool second = false;
	auto scene = [&](int i) {
		ImGuiIO& io = ImGui::GetIO();
		// A click is three frames: the pointer arrives (so the chip is hovered),
		// goes down, comes up. Events queued in frame n are seen in frame n+1.
		const auto click = [&](int f0) {
			if (i == f0)     io.AddMousePosEvent(kErrorChipX, kToolbarY);
			if (i == f0 + 1) io.AddMouseButtonEvent(0, true);
			if (i == f0 + 2) io.AddMouseButtonEvent(0, false);
		};
		click(2);
		if (i == 7) (second ? again : solo) = ConsoleView::stats();

		ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f));
		ImGui::SetNextWindowSize(ImVec2(W - 20.0f, H - 20.0f));
		ImGui::Begin("Console", nullptr,
		             ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
		             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse);
		ConsoleView::draw(hooks);
		ImGui::End();
	};
	const he_ui::Image img = shoot("console-errors-only", W, H, 8, scene);
	REQUIRE(img.valid());
	INFO("shown after the first click " << solo.shown << ", after the second " << again.shown);
	// Error + Critical: 41 + 1. The chips keep their own counts while a filter
	// is on — they say what a click WOULD show, not what is showing.
	CHECK(solo.shown == 42);
	CHECK(solo.byLevel[2] == 4);
	// The same click again, on the chip that is now the only one filled.
	second = true;
	shoot("console-errors-restored", W, H, 8, scene);
	CHECK(again.shown == 50);
}

TEST_CASE("ui shot: scrolled away from the end, the footer offers the way back")
{
	constexpr int W = 880, H = 330;
	Harness harness(W, H);
	ConsoleSession session;
	for (int i = 0; i < 60; ++i) HE_LOG_INFO(Core, "row %d of a log longer than the window", i);

	ConsoleView::Hooks hooks;
	hooks.codeFont = harness.body;

	// The footer's button sits at the bottom right; the same patch of pixels is
	// bare while the view follows the newest line.
	const auto footerInk = [](const he_ui::Image& img) {
		int ink = 0;
		// Inside the window, clear of its rounded border and the list's scrollbar.
		for (int y = 298; y < 316; ++y)
			for (int x = 740; x < 850; ++x)
			{
				std::uint8_t r, g, b, a;
				img.pixel(x, y, r, g, b, a);
				if (int(r) + int(g) + int(b) > 150) ++ink;
			}
		return ink;
	};

	int phase = 0;
	auto scene = [&](int i) {
		ImGuiIO& io = ImGui::GetIO();
		if (phase == 0)
		{
			if (i == 2) io.AddMousePosEvent(400.0f, 200.0f);
			if (i == 3) io.AddMouseWheelEvent(0.0f, 8.0f);          // up, away from the end
			if (i == 5) for (int n = 0; n < 5; ++n) HE_LOG_INFO(Core, "arrived while reading %d", n);
		}
		else   // press "Latest"
		{
			if (i == 0) io.AddMousePosEvent(815.0f, 307.0f);
			if (i == 1) io.AddMouseButtonEvent(0, true);
			if (i == 2) io.AddMouseButtonEvent(0, false);
		}
		ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f));
		ImGui::SetNextWindowSize(ImVec2(W - 20.0f, H - 20.0f));
		ImGui::Begin("Console", nullptr,
		             ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
		             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse);
		ConsoleView::draw(hooks);
		ImGui::End();
		EditorWidgets::drawQueuedHelp();
	};

	const he_ui::Image away = shoot("console-scrolled-away", W, H, 9, scene);
	REQUIRE(away.valid());
	const int inkAway = footerInk(away);

	phase = 1;
	const he_ui::Image back = shoot("console-back-at-end", W, H, 8, scene);
	const int inkBack = footerInk(back);
	INFO("footer ink: scrolled away " << inkAway << ", after Latest " << inkBack);
	CHECK(inkAway > 150);   // "Latest (5 new)" is there…
	CHECK(inkBack < 30);    // …and gone once the view follows again
}

TEST_CASE("ui shot: the category list names what has logged")
{
	constexpr int W = 880, H = 330;
	Harness harness(W, H);
	ConsoleSession session;
	logSampleSession();

	ConsoleView::Hooks hooks;
	hooks.codeFont = harness.body;

	constexpr float kCategoryX = 620.0f, kToolbarY = 52.0f;
	bool open = false;
	auto scene = [&](int i) {
		ImGuiIO& io = ImGui::GetIO();
		if (open)
		{
			if (i == 2) io.AddMousePosEvent(kCategoryX, kToolbarY);
			if (i == 3) io.AddMouseButtonEvent(0, true);
			if (i == 4) io.AddMouseButtonEvent(0, false);
		}
		ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f));
		ImGui::SetNextWindowSize(ImVec2(W - 20.0f, H - 20.0f));
		ImGui::Begin("Console", nullptr,
		             ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
		             ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoCollapse);
		ConsoleView::draw(hooks);
		ImGui::End();
		EditorWidgets::drawQueuedHelp();
	};
	const he_ui::Image closed = shoot("console-categories-closed", W, H, 4, scene);
	open = true;
	const he_ui::Image popup = shoot("console-categories", W, H, 8, scene);
	REQUIRE(closed.valid());
	REQUIRE(popup.valid());

	// The popup hangs under the button; the pixels there must differ from the
	// same spot without it. (Coarse: that something appeared, not what.)
	int changed = 0;
	for (int y = 70; y < 200; ++y)
		for (int x = 600; x < 700; ++x)
		{
			std::uint8_t r0, g0, b0, a0, r1, g1, b1, a1;
			closed.pixel(x, y, r0, g0, b0, a0);
			popup.pixel(x, y, r1, g1, b1, a1);
			if (std::abs(int(r0) - int(r1)) + std::abs(int(g0) - int(g1)) + std::abs(int(b0) - int(b1)) > 30)
				++changed;
		}
	INFO("changed pixels under the Category button: " << changed);
	CHECK(changed > 1500);
}

// ── The reader draws only the sections in view (EDT-302) ─────────────────────
// A page as long as the Node Reference, opened in its middle: with the sections
// above and below the body skipped, the frame must be the same picture as with
// every section drawn, the scroll range the same, and a jump to another section
// must still land where it lands without the skipping.
namespace
{
	HE::Ed::Docs::Page longPage()
	{
		using namespace HE::Ed::Docs;
		Page page;
		page.id      = "longpage";
		page.file    = "longpage.html";
		page.title   = "Long Page Fixture";
		page.summary = "Many sections of different heights.";
		for (int i = 0; i < 120; ++i)
		{
			Section sec;
			sec.id    = "s" + std::to_string(i);
			sec.title = "Section " + std::to_string(i);
			Block lead;
			lead.kind = BlockKind::Lead;
			lead.runs.push_back({ "The opening sentence of section " + std::to_string(i) + ".",
			                      Style::Body, "" });
			sec.blocks.push_back(lead);
			// Paragraphs of different lengths, so the sections differ in height
			// and a skipped run has to add up exactly.
			Block para;
			para.kind = BlockKind::Paragraph;
			std::string text;
			for (int w = 0; w < 12 + (i * 7) % 60; ++w) text += "word" + std::to_string(w) + " ";
			para.runs.push_back({ text, Style::Body, "" });
			sec.blocks.push_back(para);
			if (i % 4 == 0)
			{
				Block code;
				code.kind = BlockKind::Code;
				code.title = "example.lua";
				code.text  = "local a = " + std::to_string(i) + "\nprint(a)";
				sec.blocks.push_back(code);
			}
			page.sections.push_back(sec);
		}
		return page;
	}

	ImGuiWindow* docsBodyWindow()
	{
		for (ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
			if (std::strstr(w->Name, "##docsBody")) return w;
		return nullptr;
	}

	int differingPixels(const he_ui::Image& a, const he_ui::Image& b)
	{
		int differ = 0;
		for (int y = 0; y < a.height; ++y)
			for (int x = 0; x < a.width; ++x)
			{
				std::uint8_t r0, g0, b0, a0, r1, g1, b1, a1;
				a.pixel(x, y, r0, g0, b0, a0);
				b.pixel(x, y, r1, g1, b1, a1);
				if (r0 != r1 || g0 != g1 || b0 != b1) ++differ;
			}
		return differ;
	}
}

TEST_CASE("ui shot: the documentation reader skips sections out of view")
{
	constexpr int W = 1000, H = 640;
	Harness harness(W, H);
	const DocsPanel::Host host = hostOf(harness);

	HE::Ed::Docs::Library& lib = HE::Ed::Docs::library();
#ifdef HE_DOCS_BUNDLE_PATH
	REQUIRE(lib.load(HE_DOCS_BUNDLE_PATH));
#endif
	REQUIRE(lib.loaded());
	lib.appendPage(longPage());
	const auto draw = [&](int) { DocsPanel::draw(host); };

	// The reference: every section drawn, after a jump into the middle has landed.
	DocsPanel::setSectionClipping(false);
	DocsPanel::openTopic("longpage#s60");
	REQUIRE(DocsPanel::isOpen());
	const he_ui::Image all = shoot("docs-long-all", W, H, 8, draw);
	REQUIRE(all.valid());
	CHECK(DocsPanel::sectionsDrawn() == 120);
	ImGuiWindow* body = docsBodyWindow();
	REQUIRE(body);
	const float scrollAll    = body->Scroll.y;
	const float scrollMaxAll = body->ScrollMax.y;
	CHECK(scrollAll > 1000.0f);

	// Same place, skipping on: the same picture from a handful of sections.
	DocsPanel::setSectionClipping(true);
	const he_ui::Image clipped = shoot("docs-long-clipped", W, H, 3, draw);
	REQUIRE(clipped.valid());
	INFO("sections drawn with clipping: " << DocsPanel::sectionsDrawn());
	CHECK(DocsPanel::sectionsDrawn() > 0);
	CHECK(DocsPanel::sectionsDrawn() < 12);
	CHECK(body->Scroll.y == doctest::Approx(scrollAll));
	CHECK(body->ScrollMax.y == doctest::Approx(scrollMaxAll));
	CHECK(differingPixels(all, clipped) == 0);

	// A jump with skipping on lands where it lands without.
	DocsPanel::openTopic("longpage#s25");
	const he_ui::Image jumped = shoot("docs-long-jumped", W, H, 8, draw);
	const float scrollJumped = body->Scroll.y;
	DocsPanel::setSectionClipping(false);
	DocsPanel::openTopic("longpage#s25");
	const he_ui::Image jumpedAll = shoot("docs-long-jumped-all", W, H, 8, draw);
	CHECK(body->Scroll.y == doctest::Approx(scrollJumped));
	CHECK(differingPixels(jumped, jumpedAll) == 0);

	DocsPanel::setSectionClipping(true);
	DocsPanel::close();
}

// ── The search palette's keyboard, characterised (EDT-909) ───────────────────
// searchMenuBegin/Item/End rank every row and keep the highlight; the rows reuse
// buffers across frames now. What must not move: typing re-picks the best match,
// ↓ walks the rows in drawn order, Enter picks the highlighted one a frame later.
TEST_CASE("search palette: typing ranks, the arrow walks, Enter picks")
{
	constexpr int W = 600, H = 500;
	Harness harness(W, H);
	ImGuiIO& io = ImGui::GetIO();

	std::string picked;
	const auto frame = [&](bool open)
	{
		ImGui::NewFrame();
		ImGui::SetNextWindowPos(ImVec2(0, 0));
		ImGui::SetNextWindowSize(ImVec2(float(W), float(H)));
		ImGui::Begin("palette host");
		if (open) ImGui::OpenPopup("##palette");
		if (ImGui::BeginPopup("##palette"))
		{
			const std::string q = HcEditorUtil::searchMenuBegin("##q", "Search", 200.0f);
			ImGui::BeginChild("##rows", ImVec2(260.0f, 300.0f));
			// Like every caller: the rows that match are listed, the rest are not.
			for (int i = 0; i < 300; ++i)
			{
				char shown[32], label[48];
				std::snprintf(shown, sizeof(shown), "item %d", i);
				std::snprintf(label, sizeof(label), "Item %d##id%d", i, i);
				if (!q.empty() && std::string(shown).find(q) == std::string::npos) continue;
				if (HcEditorUtil::searchMenuItem(label)) picked = label;
			}
			ImGui::EndChild();
			HcEditorUtil::searchMenuEnd();
			ImGui::EndPopup();
		}
		ImGui::End();
		ImGui::Render();
	};
	const auto key = [&](ImGuiKey k)
	{
		io.AddKeyEvent(k, true);
		frame(false);
		io.AddKeyEvent(k, false);
		frame(false);
	};

	frame(true);
	frame(false);
	frame(false);
	// "Item 2" is the one exact name among "item 2", "item 20".. "item 299".
	io.AddInputCharactersUTF8("Item 2");
	frame(false);
	frame(false);
	CHECK(picked.empty());
	key(ImGuiKey_DownArrow);           // from "Item 2" to the next row drawn: "Item 20"
	key(ImGuiKey_Enter);
	frame(false);
	CHECK(picked == "Item 20##id20");

	// Many frames with the palette open must keep the choice where it was.
	picked.clear();
	for (int i = 0; i < 5; ++i) frame(false);
	CHECK(picked.empty());
}

// ── Set Quality Level, Get Quality Level and Switch on Enum on the real canvas ──
// What a graph author sees for the settings nodes (Engine::Settings::Graphics):
// the enum pins drawn as enum pins, and a Switch on Enum with one exec out per
// quality level.
TEST_CASE("ui shot: the engine-settings nodes on the HorizonCode canvas")
{
	constexpr int W = 1180, H = 560;
	Harness harness(W, H);
	namespace HC = HorizonCode;

	HC::Graph graph;
	const auto add = [&](HC::Node n, float x, float y)
	{
		n.x = x; n.y = y;
		return graph.addNode(std::move(n));
	};
	const auto call = [&](const char* id, float x, float y)
	{
		const HE::impl::ApiFn* fn = HE::impl::find(id);
		REQUIRE(fn != nullptr);
		HC::Node n; n.type = HC::NodeType::EngineCall; n.s = id; n.hasArg = fn->isExec;
		for (const auto& p : fn->params)  n.params.push_back(HE::impl::toFuncParam(p));
		for (const auto& r : fn->results) n.results.push_back(HE::impl::toFuncParam(r));
		return add(std::move(n), x, y);
	};
	const auto constEnum = [&](const char* type, int v, float x, float y)
	{
		HC::Node n; n.type = HC::NodeType::ConstEnum; n.typeName = type; n.f[0] = float(v);
		return add(std::move(n), x, y);
	};
	const auto base = [&](int id, int which)
	{
		const HC::Node* n = graph.findNode(id);
		const auto sig = HC::signatureOf(*n);
		const int execOut0 = int(sig.execIns.size());
		const int dataIn0  = execOut0 + int(sig.execOuts.size());
		const int dataOut0 = dataIn0 + int(sig.dataIns.size());
		return which == 0 ? 0 : which == 1 ? execOut0 : which == 2 ? dataIn0 : dataOut0;
	};
	const auto exec = [&](int a, int b, int out = 0)
	{ REQUIRE(graph.connect(a, base(a, 1) + out, b, base(b, 0))); };
	const auto data = [&](int a, int ai, int b, int bi)
	{ REQUIRE(graph.connect(a, base(a, 3) + ai, b, base(b, 2) + bi)); };

	HC::Node ev; ev.type = HC::NodeType::Event; ev.s = "Apply";
	const int evId  = add(std::move(ev), 20.0f, 60.0f);
	const char* kSetting = "engine:Settings.Graphics.QualitySetting";
	const char* kLevel   = "engine:Settings.Graphics.QualityLevel";
	const int set   = call("Settings.Graphics.setLevel", 250.0f, 120.0f);
	const int what  = constEnum(kSetting, 8, 20.0f, 340.0f);
	const int lvl   = constEnum(kLevel, 0, 20.0f, 440.0f);
	const int get   = call("Settings.Graphics.level", 520.0f, 300.0f);
	const int what2 = constEnum(kSetting, 8, 300.0f, 440.0f);
	HC::Node swn; swn.type = HC::NodeType::SwitchOnEnum; swn.typeName = kLevel;
	HE::EnumDef def;
	REQUIRE(HE::TypeRegistry::instance().getEnum(kLevel, def));
	for (const auto& e : def.entries) swn.params.push_back({ e.name, HC::PinType::Exec, false, {} });
	const int sw = add(std::move(swn), 800.0f, 120.0f);

	exec(evId, set);
	data(what, 0, set, 0);
	data(lvl, 0, set, 1);
	data(what2, 0, get, 0);
	exec(set, sw);
	data(get, 0, sw, 0);

	GraphEditor::State ge;
	ge.pan  = ImVec2(0.0f, 0.0f);
	ge.zoom = 1.0f;
	int selected = 0;
	HcGraphHost::Host host;
	host.graph        = &graph;
	host.ge           = &ge;
	host.selectedNode = &selected;
	host.title        = [](const HC::Node& n) { return HcGraphHost::defaultNodeTitle(n); };
	GraphEditor::Model m = HcGraphHost::buildModel(host);

	const he_ui::Image img = shoot("hc-engine-settings-nodes", W, H, 4, [&](int)
	{
		ImGui::SetNextWindowPos(ImVec2(0, 0));
		ImGui::SetNextWindowSize(ImVec2(float(W), float(H)));
		ImGui::Begin("##canvas", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings);
		GraphEditor::draw("##ge", m, ge, ImVec2(float(W), float(H)));
		ImGui::End();
	});
	REQUIRE(img.valid());
	CHECK(img.inkedPixels(kBgR, kBgG, kBgB) > 20000);
	CHECK(HcGraphHost::defaultNodeTitle(*graph.findNode(set)) == "Set Quality Level");
	CHECK(HcGraphHost::defaultNodeTitle(*graph.findNode(get)) == "Get Quality Level");
}

// The same nodes as the author finds them: the add menu, searched for "quality".
TEST_CASE("ui shot: the add menu finds the engine-settings nodes")
{
	constexpr int W = 520, H = 560;
	Harness harness(W, H);
	namespace HC = HorizonCode;

	HC::Graph graph;
	GraphEditor::State ge;
	int selected = 0;
	HcGraphHost::Host host;
	host.graph        = &graph;
	host.ge           = &ge;
	host.selectedNode = &selected;
	host.title        = [](const HC::Node& n) { return HcGraphHost::defaultNodeTitle(n); };
	// The level script's own categories: the engine API sits under them all.
	const HcGraphHost::MenuOpts menus = {
		{ "Flow", "Events", "Reference", "UI", "Literals", "Math", "Logic", "String",
		  "Array", "Set", "Map", "Debug" }, {}, {}, {} };
	host.menus = &menus;

	const he_ui::Image img = shoot("hc-add-menu-quality", W, H, 4, [&](int)
	{
		ImGui::SetNextWindowPos(ImVec2(10, 10));
		ImGui::SetNextWindowSize(ImVec2(float(W) - 20.0f, float(H) - 20.0f));
		ImGui::Begin("##addmenu", nullptr, ImGuiWindowFlags_NoSavedSettings);
		HcGraphHost::drawAddMenuTail(host, "quality");
		ImGui::End();
	});
	REQUIRE(img.valid());
	CHECK(img.inkedPixels(kBgR, kBgG, kBgB) > 5000);
}

// Design B (Thema 360): public engine-API nodes in a graph — slate header, the
// module's stripe and tag — beside an old engine call for comparison.
//     HE_UI_DUMP_DIR=<dir> he_tests -tc="ui shot: Design B*"
TEST_CASE("ui shot: Design B engine nodes carry their module's stripe and tag")
{
	namespace HC = HorizonCode;
	using NT = HC::NodeType;
	HC::Graph g;
	const auto engineNode = [&](const char* id, float x, float y) {
		const HE::impl::ApiFn* fn = HE::impl::find(id);
		REQUIRE(fn != nullptr);
		const int n = HcGraphHost::addNode(g, NT::EngineCall, ImVec2(x, y), 0);
		HC::Node& node = *g.findNode(n);
		node.s = fn->id; node.hasArg = fn->isExec;
		for (const auto& p : fn->params)  node.params.push_back(HE::impl::toFuncParam(p));
		for (const auto& r : fn->results) node.results.push_back(HE::impl::toFuncParam(r));
		return n;
	};
	const int ev = HcGraphHost::addNode(g, NT::Event, ImVec2(0, 20), 0);
	g.findNode(ev)->s = "BeginPlay";
	const int set = engineNode("Rendering.DLSS.Upscaling.setMode", 200, 20);
	// A node saved before Thema 360: no row answers its old id any more (the
	// last old group, hc, moved with queue item 12), so it is built by hand.
	const int old = HcGraphHost::addNode(g, NT::EngineCall, ImVec2(470, 20), 0);
	g.findNode(old)->s = "hc.watch";
	g.findNode(old)->hasArg = true;
	engineNode("World.Transform.forward", 200, 150);
	engineNode("World.Entity.findByName", 470, 150);
	CHECK(g.connect(ev, HcGraphHost::pinRanges(*g.findNode(ev)).execOut0,
	                set, HcGraphHost::pinRanges(*g.findNode(set)).execIn0));
	CHECK(g.connect(set, HcGraphHost::pinRanges(*g.findNode(set)).execOut0,
	                old, HcGraphHost::pinRanges(*g.findNode(old)).execIn0));

	const int w = 760, h = 260;
	Harness harness(w, h);
	GraphEditor::State ge;
	ge.pan = ImVec2(20.0f, 20.0f);
	int selected = 0;
	HcGraphHost::Host host;
	host.graph = &g; host.ge = &ge; host.selectedNode = &selected;
	host.title = [](const HC::Node& n) { return HcGraphHost::defaultNodeTitle(n); };
	host.onEdit = [](bool) {};
	GraphEditor::Model m = HcGraphHost::buildModel(host);
	REQUIRE(m.headerStripe);
	CHECK(m.headerStripe(set) != 0);
	CHECK(m.headerStripe(old) == 0);
	CHECK(m.headerTag(set) == "RND");
	const he_ui::Image img = shoot("hc_design_b", w, h, 4, [&](int) {
		ImGui::SetNextWindowPos(ImVec2(0, 0));
		ImGui::SetNextWindowSize(ImVec2(float(w), float(h)));
		ImGui::Begin("graph", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
		             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
		GraphEditor::draw("designb", m, ge, ImGui::GetContentRegionAvail());
		ImGui::End();
	});
	CHECK(img.valid());
}
