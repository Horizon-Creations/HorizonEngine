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
// Drives the REAL panel headless: types into a state's name field on the canvas,
// works the transition and parameter rows, then asks the saved graph.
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

	// anyState: the transition starts from Any State, with Idle's id left in it,
	// which only a file written elsewhere has.
	explicit Tab(bool anyState = false)
	{
		fs::create_directories(root);
		content.setContentRoot(root.string());
		ctx.contentManager = &content;

		HE::AnimatorStateMachineGraph g;
		HE::AnimationState idle; idle.id = 1; idle.name = "Idle"; idle.x = 40.0f;  idle.y = 80.0f;
		HE::AnimationState run;  run.id  = 2; run.name  = "Run";  run.x  = 360.0f; run.y  = 160.0f;
		g.states = { idle, run };
		HE::AnimationTransition t;
		t.fromStateId = 1; t.toStateId = 2; t.fromAnyState = anyState;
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

const ImGuiWindow* child(const char* name)
{
	const ImGuiWindow* found = nullptr;
	for (const ImGuiWindow* w : ImGui::GetCurrentContext()->Windows)
		if (std::string(w->Name).find(name) != std::string::npos) found = w;
	REQUIRE(found);
	return found;
}

// Where the graph point (x, y) is on screen.
ImVec2 onCanvas(float x, float y)
{
	const ImVec2 origin = child("##asmCanvas")->ContentRegionRect.Min;
	const ImVec2 pan    = GraphEditor::State{}.pan;
	return ImVec2(origin.x + pan.x + x, origin.y + pan.y + y);
}

// ── The side column's controls, by the ids they are drawn with ───────────────
ImGuiID sideId(const char* label) { return ImHashStr(label, 0, child("##asmSide")->ID); }
ImGuiID in(ImGuiID seed, const char* label) { return ImHashStr(label, 0, seed); }
ImGuiID in(ImGuiID seed, int index) { return ImHashData(&index, sizeof(index), seed); }
ImGuiID transition(int i) { return in(sideId("Transitions##sm"), i); }
ImGuiID param(const char* name) { return in(sideId("Default Params##sm"), name); }

// Moves the mouse down the side column until it is on that control.
bool hover(Tab& t, ImGuiID id)
{
	const ImGuiContext& g = *ImGui::GetCurrentContext();
	const ImGuiWindow*  w = child("##asmSide");
	for (float y = w->Pos.y + 6.0f; y < w->Pos.y + w->Size.y; y += 6.0f)
		for (float x = w->Pos.x + 14.0f; x < w->Pos.x + w->Size.x; x += 10.0f)
		{
			ImGui::GetIO().AddMousePosEvent(x, y);
			t.frame();
			if (g.HoveredId == id) return true;
		}
	return false;
}

void press(Tab& t, ImGuiID id)
{
	REQUIRE(hover(t, id));
	const ImVec2 m = ImGui::GetIO().MousePos;
	t.click(m.x, m.y);
}

void type(Tab& t, const char* text)
{
	ImGui::GetIO().AddInputCharactersUTF8(text);
	t.frame(); t.frame();
}

// Opens a list and picks its entry `index` of `count`.
void pick(Tab& t, ImGuiID id, int index, int count)
{
	const ImGuiContext& g = *ImGui::GetCurrentContext();
	press(t, id);
	REQUIRE(g.OpenPopupStack.Size == 1);
	REQUIRE(g.OpenPopupStack[0].Window);
	const ImGuiWindow* list = g.OpenPopupStack[0].Window;
	t.click(list->Pos.x + 20.0f, list->Pos.y + list->Size.y * (float(index) + 0.5f) / float(count));
	CHECK(g.OpenPopupStack.Size == 0);
}

void drag(Tab& t, ImVec2 from, ImVec2 to)
{
	ImGui::GetIO().AddMousePosEvent(from.x, from.y);
	t.frame(); t.frame();
	t.frame(true);
	for (int i = 1; i <= 4; ++i)
	{
		const float f = float(i) / 4.0f;
		ImGui::GetIO().AddMousePosEvent(from.x + (to.x - from.x) * f, from.y + (to.y - from.y) * f);
		t.frame(true);
	}
	t.frame(true);
	t.frame(); t.frame();
}

// Clicks the name field of the node at (x, y) on the canvas: first in its body,
// under the title bar and the one row of pins. Aimed, not searched for: a stray
// click on a pin edits the graph.
bool focusName(Tab& t, float x, float y, const std::string& text)
{
	const ImVec2 at = onCanvas(x + 30.0f, y + GraphEditor::kTitleH + GraphEditor::kRowH + 12.0f);
	t.click(at.x, at.y);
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

TEST_CASE("animator tab: a transition gains and loses conditions")
{
	Tab t;
	press(t, in(transition(0), "+ Condition##t"));
	CHECK(t.saved().transitions[0].conditions.size() == 1); // an empty row is not a condition

	const ImGuiID added = in(transition(0), 1);
	press(t, in(added, "Param##t"));
	type(t, "ju");
	type(t, "mp"); // the row was kept after the first letters: the field still has the keyboard
	pick(t, in(added, "Op##t"), 4, 5); // is set
	{
		const HE::AnimatorStateMachineGraph g = t.saved();
		REQUIRE(g.transitions[0].conditions.size() == 2);
		CHECK(g.transitions[0].conditions[0].paramName == "speed");
		CHECK(g.transitions[0].conditions[1].paramName == "jump");
		CHECK(g.transitions[0].conditions[1].op == HE::TransitionOp::IsSet);
	}

	press(t, in(in(transition(0), 0), "\xc3\x97##c"));
	{
		const HE::AnimatorStateMachineGraph g = t.saved();
		REQUIRE(g.transitions[0].conditions.size() == 1);
		CHECK(g.transitions[0].conditions[0].paramName == "jump");
	}
}

TEST_CASE("animator tab: Any State, exit time, interruption and a parameter's type")
{
	Tab t;
	press(t, in(transition(0), "Any State##t"));
	CHECK_FALSE(hover(t, in(transition(0), "From##t"))); // nothing would read it
	press(t, in(transition(0), "Has Exit Time##t"));
	REQUIRE(hover(t, in(transition(0), "Exit Time##t")));
	const ImVec2 m = ImGui::GetIO().MousePos;
	drag(t, m, ImVec2(m.x + 60.0f, m.y));
	pick(t, in(transition(0), "Interruption##t"), 2, 3);
	press(t, in(transition(0), "+ Condition##t"));
	press(t, in(in(transition(0), 1), "Param##t"));
	type(t, "jump");
	press(t, sideId("Default Params##sm"));
	pick(t, in(param("speed"), "##type"), 1, 4); // Int: a typed value is a whole number too
	ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, true);
	press(t, in(param("speed"), "##value"));
	ImGui::GetIO().AddKeyEvent(ImGuiMod_Ctrl, false);
	t.frame();
	type(t, "1.6");
	CHECK(t.saved().defaultParams.at("speed") == 2.0f);
	pick(t, in(param("speed"), "##type"), 3, 4);
	CHECK(t.saved().defaultParams.at("speed") == 1.0f); // on, whatever number it was
	press(t, in(param("speed"), "##value"));

	const HE::AnimatorStateMachineGraph g = t.saved();
	REQUIRE(g.transitions.size() == 1);
	const HE::AnimationTransition& tr = g.transitions[0];
	CHECK(tr.fromAnyState);
	CHECK(tr.fromStateId == 0);
	CHECK(tr.toStateId == 2);
	CHECK(tr.hasExitTime);
	CHECK(tr.exitTime > 0.9f);
	CHECK(tr.interruption == HE::TransitionInterruption::Next);
	CHECK(tr.conditions.size() == 2);
	REQUIRE(g.paramTypes.count("speed") == 1);
	CHECK(g.paramTypes.at("speed") == HE::ParamType::Trigger);
	CHECK(g.defaultParams.at("speed") == 0.0f);
	t.dump("animator_transition_any_exit.bmp");
}

TEST_CASE("animator tab: the canvas connects Any State, and moving it is no edit")
{
	Tab t;
	// Above the topmost state, over the leftmost.
	const ImVec2 node(40.0f, 0.0f);
	const ImVec2 title = onCanvas(node.x + 30.0f, node.y + GraphEditor::kTitleH * 0.5f);
	drag(t, title, ImVec2(title.x + 40.0f, title.y));
	CHECK_FALSE(AnimatorStateMachineEditorPanel::isDirty(t.abs));

	GraphEditor::Model m;
	m.title = [](int) { return std::string("Any State"); };
	m.pins  = [](int) { return std::vector<GraphEditor::Pin>{ { 0, "Out", 0, false, true } }; };
	const ImVec2 out = GraphEditor::pinGraphOffset(m, -1, 0, false);
	drag(t, onCanvas(node.x + 40.0f + out.x, node.y + out.y),
	     onCanvas(362.0f, 160.0f + GraphEditor::kTitleH + GraphEditor::kRowH * 0.5f)); // Run's In
	CHECK(AnimatorStateMachineEditorPanel::isDirty(t.abs));

	const HE::AnimatorStateMachineGraph g = t.saved();
	REQUIRE(g.transitions.size() == 2);
	CHECK(g.transitions[1].fromAnyState);
	CHECK(g.transitions[1].fromStateId == 0);
	CHECK(g.transitions[1].toStateId == 2);
	CHECK(g.states.size() == 2); // the node is nobody's state
}

TEST_CASE("animator tab: deleting a state keeps an Any State transition that only names it")
{
	Tab t(true);
	const ImVec2 idle = onCanvas(40.0f + 30.0f, 80.0f + GraphEditor::kTitleH * 0.5f);
	t.click(idle.x, idle.y);
	ImGui::GetIO().AddKeyEvent(ImGuiKey_Delete, true);
	t.frame();
	ImGui::GetIO().AddKeyEvent(ImGuiKey_Delete, false);
	t.frame();

	const HE::AnimatorStateMachineGraph g = t.saved();
	REQUIRE(g.states.size() == 1);
	CHECK(g.states[0].name == "Run");
	CHECK(g.transitions.size() == 1);
}
#endif // HE_EDITOR_DEPS_DIR
