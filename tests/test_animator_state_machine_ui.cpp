#include "doctest.h"
#include "ImGuiSoftwareRaster.h"
#include "TestFsUtil.h"

#include "AnimatorStateMachineEditorPanel.h"
#include "EditorApplication.h"   // AppContext
#include "EditorSelection.h"
#include "EditorTheme.h"
#include "EditorUndo.h"
#include "GraphEditor.h"         // where a node's body starts

#include <AnimatorStateMachine/AnimatorStateMachineGraph.h>
#include <ContentManager/Assets.h>
#include <ContentManager/ContentManager.h>
#include <HorizonScene/HorizonWorld.h>

#include <imgui.h>
#include <imgui_internal.h>      // the active InputText's state, the popup stack

#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

// ── The Animator State Machine tab: transitions hold state ids ───────────────
// Drives the REAL panel headless: types into a state's name field on the canvas
// and picks a state in a transition's From list, then asks the saved graph.
//
//     HE_UI_DUMP_DIR=/tmp/ui ./he_tests --source-file='*test_animator_state_machine_ui.cpp'

#ifdef HE_EDITOR_DEPS_DIR
namespace
{
namespace fs = std::filesystem;

constexpr int W = 1280, H = 720;

struct Harness
{
	Harness()
	{
		ImGui::CreateContext();
		ImGuiIO& io = ImGui::GetIO();
		io.DisplaySize = ImVec2(float(W), float(H));
		io.DeltaTime   = 1.0f / 60.0f;
		io.IniFilename = nullptr;
		io.LogFilename = nullptr;
		io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures;
		io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;
		const std::string font = std::string(HE_EDITOR_DEPS_DIR) + "/Fonts/Roboto_Condensed-Bold.ttf";
		if (fs::exists(font)) io.FontDefault = io.Fonts->AddFontFromFileTTF(font.c_str(), 15.0f);
		HE::Ed::applyHorizonDarkTheme();
	}
	~Harness() { ImGui::DestroyContext(); }
};

struct ContextBits
{
	EditorConfig    config;
	bool            vsync = false;
	std::string     backendName;
	EditorSelection selection;
	std::string     scenePath;
	bool            exitRequested = false, projectLoaded = true;
	bool            refreshPending = false, refreshDone = false;
	int   fpsOffset = 0, fpsCount = 0;
	float fpsAccum = 0.0f, smoothFps = 0.0f;
	std::vector<AppContext::EditorTab> tabs;
	int   activeTab = 0;
	float cbTreeWidth = 200.0f;
	int   hubPreset = 0, hubLang = 0;
	bool  hubFx = false;
	std::string hubCreateError, hubOpenError;
	int   hubRemoveIndex = -1;
	bool  hubRemoveRequested = false;
	std::string dirResult, fileResult;
	bool  dirReady = false, fileReady = false;

	AppContext make(HorizonWorld& world, EditorUndo& undo)
	{
		AppContext ctx{
			.editorConfig          = config,
			.vsync                 = vsync,
			.backendName           = backendName,
			.selection             = selection,
			.currentScenePath      = scenePath,
			.exitRequested         = exitRequested,
			.projectLoaded         = projectLoaded,
			.contentRefreshPending = refreshPending,
			.contentRefreshDone    = refreshDone,
			.fpsHistoryOffset      = fpsOffset,
			.fpsAccum              = fpsAccum,
			.fpsAccumCount         = fpsCount,
			.smoothFps             = smoothFps,
			.tabs                  = tabs,
			.activeTab             = activeTab,
			.cbTreeWidth           = cbTreeWidth,
			.hubSelectedPreset     = hubPreset,
			.hubSelectedLang       = hubLang,
			.hubAdvancedShaderFx   = hubFx,
			.hubCreateError        = hubCreateError,
			.hubOpenError          = hubOpenError,
			.hubRemoveIndex        = hubRemoveIndex,
			.hubRemoveRequested    = hubRemoveRequested,
			.pendingDirResult      = dirResult,
			.pendingDirReady       = dirReady,
			.pendingFileResult     = fileResult,
			.pendingFileReady      = fileReady,
		};
		ctx.world   = &world;
		ctx.undoSys = &undo;
		return ctx;
	}
};

// Idle (id 1) on the left, Run (id 2) on the right, one transition Idle -> Run.
struct Tab
{
	fs::path       root = fs::temp_directory_path() / ("he_asm_ui_" + std::to_string(std::rand()));
	ContentManager content;
	Harness        harness;
	HorizonWorld   world;
	EditorUndo     undo;
	ContextBits    bits;
	AppContext     ctx = bits.make(world, undo);
	std::string    abs = (root / "Player.hasset").string();

	Tab()
	{
		fs::create_directories(root);
		content.setContentRoot(root.string());
		ctx.contentManager = &content;

		HE::AnimatorStateMachineGraph g;
		HE::AnimationState idle; idle.id = 1; idle.name = "Idle"; idle.x = 40.0f;  idle.y = 80.0f;
		HE::AnimationState run;  run.id  = 2; run.name  = "Run";  run.x  = 360.0f; run.y  = 160.0f;
		g.states = { idle, run };
		HE::AnimationTransition t;
		t.fromStateId = 1; t.toStateId = 2;
		t.conditions = { { "speed", HE::TransitionOp::Greater, 0.5f } };
		g.transitions = { t };
		g.startState = "Run";
		g.defaultParams["speed"] = 0.0f;

		AnimatorStateMachineAsset a;
		a.type = HE::AssetType::AnimatorStateMachine;
		a.name = "Player"; a.path = "Player.hasset";
		a.graphJson = HE::animatorStateMachineToJson(g);
		REQUIRE(content.saveAsset(a));
		for (int i = 0; i < 3; ++i) frame();
	}
	~Tab()
	{
		AnimatorStateMachineEditorPanel::forget(abs);
		he_test::removeAllQuiet(root);
	}

	void frame(bool mouseDown = false, he_ui::Image* shot = nullptr)
	{
		ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, mouseDown);
		ImGui::NewFrame();
		AnimatorStateMachineEditorPanel::render(ctx, abs, ImVec2(0.0f, 0.0f), ImVec2(float(W), float(H)));
		ImGui::Render();
		if (shot) *shot = he_ui::rasterize(ImGui::GetDrawData(), W, H);
	}

	void click(float x, float y)
	{
		ImGui::GetIO().AddMousePosEvent(x, y);
		frame(); frame();
		frame(true);
		frame(); frame();
	}

	void dump(const char* file)
	{
		const char* dir = std::getenv("HE_UI_DUMP_DIR");
		if (!dir) return;
		he_ui::Image img;
		ImGui::GetIO().AddMousePosEvent(float(W) - 4.0f, float(H) - 4.0f);
		for (int i = 0; i < 3; ++i) frame(false, i == 2 ? &img : nullptr);
		CHECK(he_ui::writeBmp(img, (fs::path(dir) / file).string()));
	}

	// What the tab's Save writes.
	HE::AnimatorStateMachineGraph saved()
	{
		REQUIRE(AnimatorStateMachineEditorPanel::save(ctx, abs));
		const AnimatorStateMachineAsset* a =
			content.getAnimatorStateMachine(content.loadAsset("Player.hasset"));
		REQUIRE(a);
		HE::AnimatorStateMachineGraph g;
		REQUIRE(HE::animatorStateMachineFromJson(a->graphJson, g));
		return g;
	}
};

// Clicks the name field of the node at (x, y) on the canvas: first in its body,
// under the title bar and the one row of pins. Aimed, not searched for: a stray
// click on a pin edits the graph.
bool focusName(Tab& t, float x, float y, const std::string& text)
{
	const ImGuiWindow* canvas = nullptr;
	for (const ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
		if (std::string(w->Name).find("##asmCanvas") != std::string::npos) canvas = w;
	REQUIRE(canvas);
	const ImVec2 origin = canvas->ContentRegionRect.Min;
	const ImVec2 pan    = GraphEditor::State{}.pan;
	t.click(origin.x + pan.x + x + 30.0f,
	        origin.y + pan.y + y + GraphEditor::kTitleH + GraphEditor::kRowH + 12.0f);
	const ImGuiInputTextState* s = ImGui::GetInputTextState(ImGui::GetActiveID());
	return s && text == s->TextA.Data;
}
} // namespace

TEST_CASE("animator tab: renaming a state on the canvas leaves its transition connected")
{
	Tab t;
	REQUIRE(focusName(t, 360.0f, 160.0f, "Run"));
	ImGui::GetIO().AddInputCharactersUTF8("X");
	t.frame(); t.frame();
	t.click(float(W) - 4.0f, float(H) - 4.0f); // leaves the field

	const HE::AnimatorStateMachineGraph g = t.saved();
	REQUIRE(g.states.size() == 2);
	CHECK(g.states[1].id == 2);
	CHECK(g.states[1].name.size() == 4);
	CHECK(g.states[1].name.find('X') != std::string::npos);
	CHECK(g.startState == g.states[1].name); // a name, and it followed
	REQUIRE(g.transitions.size() == 1);
	CHECK(g.transitions[0].fromStateId == 1);
	CHECK(g.transitions[0].toStateId == 2);
	t.dump("animator_state_renamed.bmp");
}

TEST_CASE("animator tab: a transition's From list picks a state")
{
	Tab t;
	const ImGuiContext& g = *ImGui::GetCurrentContext();
	// The first list down the side column is From.
	for (float y = 60.0f; y < float(H) && g.OpenPopupStack.Size == 0; y += 8.0f)
		t.click(float(W) - 200.0f, y);
	REQUIRE(g.OpenPopupStack.Size == 1);
	REQUIRE(g.OpenPopupStack[0].Window);
	const ImGuiWindow* list = g.OpenPopupStack[0].Window;
	t.click(list->Pos.x + 20.0f, list->Pos.y + list->Size.y * 0.75f); // the second of two
	CHECK(g.OpenPopupStack.Size == 0);

	const HE::AnimatorStateMachineGraph saved = t.saved();
	REQUIRE(saved.transitions.size() == 1);
	CHECK(saved.transitions[0].fromStateId == 2);
	CHECK(saved.transitions[0].toStateId == 2);
	REQUIRE(saved.states.size() == 2);
	CHECK(saved.states[0].name == "Idle");
}
#endif // HE_EDITOR_DEPS_DIR
