#include "doctest.h"
#include "ImGuiSoftwareRaster.h"

#include "InspectorPanel.h"
#include "EditorApplication.h"   // AppContext
#include "EditorSelection.h"
#include "EditorUndo.h"
#include "EditorTheme.h"
#include "EditorWidgets.h"
#include "HcEditorUtil.h"     // listAssets: what the material picker offers
#include "EditorHelp.h"      // referenceTopic: which entry a hovered control resolves to

#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/EntityActive.h>
#include <HorizonScene/SceneSerializer.h>
#include <HorizonScene/Components/CameraComponent.h>
#include <HorizonScene/Components/CameraRigComponent.h>
#include <HorizonScene/Components/EnvironmentComponent.h>
#include <HorizonScene/Components/FoliageComponent.h>
#include <HorizonScene/Components/InactiveComponent.h>
#include <HorizonScene/Components/LightComponent.h>
#include <HorizonScene/Components/NameComponent.h>
#include <HorizonScene/Components/NetworkComponent.h>
#include <HorizonScene/Components/RigidBodyComponent.h>
#include <HorizonScene/Components/SplineComponent.h>
#include <HorizonScene/Components/TerrainComponent.h>
#include <HorizonScene/WaterField.h>
#include <HorizonScene/Components/TransformComponent.h>
#include <HorizonScene/Components/MaterialComponent.h>
#include <HorizonScene/Components/WeatherComponent.h>
#include <HorizonScene/Components/UICanvasComponent.h>
#include <HorizonScene/Components/UIImageComponent.h>
#include <HorizonScene/Components/UITextComponent.h>
#include <UIWidget/UIWidgetTree.h>   // UICanvasScaleMode

#include <ContentManager/ContentManager.h>
#include <ContentManager/DefaultAssets.h>

#include <imgui.h>
#include <imgui_internal.h>   // GetHoveredID, the open-popup stack

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

// ── The Details panel, driven headless ───────────────────────────────────────
// Two things on the panel that a unit test of the serializer cannot vouch for:
// that the Active box at the top really is a click away and lands in the undo
// history, and that a component header's right-click menu really offers Copy /
// Paste Component Values / Reset to Default / Remove Component and that those
// items do what they say to the world. So this drives the real panel
// (InspectorPanel::renderFor with a real AppContext) in a headless ImGui
// context, finds the items by asking ImGui what is under the pointer, clicks
// them, and reads the world and the clipboard afterwards. Same harness shape
// as tests/test_outliner_ui.cpp.

using namespace HE::Ed;

namespace
{
	constexpr int W = 420, H = 520;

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
#ifdef HE_EDITOR_DEPS_DIR
			const std::string font = std::string(HE_EDITOR_DEPS_DIR) + "/Fonts/Roboto_Condensed-Bold.ttf";
			if (std::FILE* f = std::fopen(font.c_str(), "rb"))
			{
				std::fclose(f);
				ImFontConfig cfg;
				cfg.OversampleH = 2;
				cfg.OversampleV = 2;
				io.FontDefault = io.Fonts->AddFontFromFileTTF(font.c_str(), 15.0f, &cfg);
			}
#endif
			applyHorizonDarkTheme();
		}
		~Harness() { ImGui::DestroyContext(); }
	};

	// Everything AppContext insists on being given, in one place.
	struct ContextBits
	{
		EditorConfig    config;
		bool            vsync = false;
		std::string     backendName = "Software";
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

	struct Panel
	{
		AppContext&  ctx;
		HorizonWorld& world;
		Entity        entity;
		ImGuiID       lightHeader   = 0;   // the "Light" CollapsingHeader's id, read inside the window
		ImGuiID       networkHeader = 0;   // the "Replication" one, likewise
		ImGuiID       replicatesBox = 0;   // and the one switch inside it
		ImGuiID       activeBox     = 0;   // the Active checkbox's id, likewise
		ImGuiID       splineClosed  = 0;   // the Spline section's Closed switch, likewise
		ImGuiID       splinePlus    = 0;   // its "Add Point" button
		ImGuiID       splineRemove0 = 0;   // the Remove button on its first point row
	};

	// One frame of the panel at a fixed place, with the pointer where the
	// caller put it and the two mouse buttons as given. Returns the id ImGui
	// says the pointer is on.
	ImGuiID frame(Panel& p, bool left, bool right = false, he_ui::Image* shot = nullptr)
	{
		ImGuiIO& io = ImGui::GetIO();
		io.AddMouseButtonEvent(ImGuiMouseButton_Left, left);
		io.AddMouseButtonEvent(ImGuiMouseButton_Right, right);
		ImGui::NewFrame();
		ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f));
		ImGui::SetNextWindowSize(ImVec2(float(W) - 20.0f, float(H) - 20.0f));
		ImGui::Begin("Details");
		p.lightHeader   = ImGui::GetID("Light");
		p.networkHeader = ImGui::GetID("Replication");
		p.replicatesBox = ImGui::GetID("Replicates");
		p.activeBox     = ImGui::GetID("##entity_active");
		p.splineClosed  = ImGui::GetID("Closed##spline");
		p.splinePlus    = ImGui::GetID("Add Point");
		ImGui::PushID(0);
		p.splineRemove0 = ImGui::GetID("Remove##splinept");
		ImGui::PopID();
		InspectorPanel::renderFor(p.ctx, p.world, p.entity, p.ctx.undoSys);
		ImGui::End();
		EditorWidgets::drawQueuedHelp();
		const ImGuiID hovered = ImGui::GetHoveredID();
		ImGui::Render();
		if (shot) *shot = he_ui::rasterize(ImGui::GetDrawData(), W, H);
		return hovered;
	}

	// What is under the pointer at (x, y), settled: ImGui resolves hover from
	// the previous frame, so the answer is the second frame's.
	ImGuiID idAt(Panel& p, float x, float y)
	{
		ImGui::GetIO().AddMousePosEvent(x, y);
		frame(p, false);
		return frame(p, false);
	}

	void clickAt(Panel& p, float x, float y, bool rightButton = false)
	{
		ImGui::GetIO().AddMousePosEvent(x, y);
		frame(p, false);
		frame(p, false);
		frame(p, !rightButton, rightButton);
		frame(p, false);
		frame(p, false);
	}

	// Where the pointer first lands on `wanted`, walking down at x. -1 if
	// never.
	float yOf(Panel& p, ImGuiID wanted, float x)
	{
		for (float y = 12.0f; y < float(H) - 12.0f; y += 2.0f)
			if (idAt(p, x, y) == wanted) return y + 4.0f;
		return -1.0f;
	}

	// The items below (x, yFrom), top to bottom, as the pointer sees them:
	// every new non-zero id is a new item. What a just-opened context menu's
	// entries look like from the outside.
	struct Row { ImGuiID id; float yMid; };
	std::vector<Row> itemsBelow(Panel& p, float x, float yFrom, float yTo)
	{
		std::vector<Row> rows;
		ImGuiID last = 0; float yStart = 0.0f;
		for (float y = yFrom; y < yTo; y += 2.0f)
		{
			const ImGuiID id = idAt(p, x, y);
			if (id == last) continue;
			if (last != 0) rows.push_back({ last, (yStart + y - 2.0f) * 0.5f });
			last = id; yStart = y;
		}
		if (last != 0) rows.push_back({ last, (yStart + yTo) * 0.5f });
		return rows;
	}

	bool popupOpen() { return GImGui->OpenPopupStack.Size > 0; }
}

TEST_CASE("inspector ui: the Active box is the first thing on the panel and one click flips it, undoably")
{
	Harness harness;
	HorizonWorld world;
	EditorUndo   undo;
	undo.setWorld(&world);
	auto& reg = world.registry();

	const Entity lamp = world.createEntity("Lamp");
	reg.emplace<TransformComponent>(lamp);
	LightComponent light; light.intensity = 7.5f;
	reg.emplace<LightComponent>(lamp, light);

	ContextBits bits;
	AppContext ctx = bits.make(world, undo);
	Panel p{ ctx, world, lamp };

	// Pointer away, a few frames to settle the layout; one shot to look at.
	ImGui::GetIO().AddMousePosEvent(float(W) - 2.0f, float(H) - 2.0f);
	he_ui::Image img;
	for (int i = 0; i < 4; ++i) frame(p, false, false, i == 3 ? &img : nullptr);
	REQUIRE(img.valid());
	if (const char* dir = std::getenv("HE_UI_DUMP_DIR"); dir && *dir)
		he_ui::writeBmp(img, std::string(dir) + "/inspector-lamp.bmp");

	// Down the LEFT edge, by id: the Active box is the first item of the panel
	// proper, in front of the name field, under the window's title bar. Found
	// by its id rather than by counting — the border grip and the title bar's
	// arrow are items too, and how many of them the pointer meets on the way
	// down is the window's business, not this test's.
	const float leftX = 10.0f + ImGui::GetStyle().WindowPadding.x + 6.0f;
	REQUIRE(p.activeBox != 0);
	const float boxY = yOf(p, p.activeBox, leftX);
	REQUIRE_MESSAGE(boxY > 0.0f, "the Active box is not under the pointer anywhere down the left edge");
	// It sits ABOVE the first component header — it is the entity's, not a
	// component's.
	CHECK(boxY < yOf(p, p.lightHeader, 10.0f + (float(W) - 20.0f) * 0.5f));

	REQUIRE(HE::isEntityActiveSelf(reg, lamp));
	REQUIRE_FALSE(undo.canUndo());
	clickAt(p, leftX, boxY);
	CHECK_FALSE(HE::isEntityActiveSelf(reg, lamp));
	CHECK_FALSE(HE::isEntityActive(reg, lamp));
	// It was an undo step ...
	CHECK(undo.canUndo());
	// ... and the click did not touch the light beside it.
	CHECK(reg.get<LightComponent>(lamp).intensity == doctest::Approx(7.5f));
	// Again: on.
	clickAt(p, leftX, boxY);
	CHECK(HE::isEntityActiveSelf(reg, lamp));

	// Undo takes the LAST flip back — the entity is off again — and no second
	// tag appeared anywhere along the way.
	REQUIRE(undo.undo());
	CHECK(reg.view<InactiveComponent>().size() == 1);
	REQUIRE(undo.undo());
	CHECK(reg.view<InactiveComponent>().size() == 0);
}

TEST_CASE("inspector ui: a spline's Details section closes the line, adds and removes points, each one undo step")
{
	// The numeric half of the spline tool (the Scene toolbar's Spline mode is the
	// other): the section has to be on the panel for an entity that carries a
	// SplineComponent, and its three gestures have to land in the world AND in
	// the undo history, one step each.
	Harness harness;
	HorizonWorld world;
	EditorUndo   undo;
	undo.setWorld(&world);
	auto& reg = world.registry();

	const Entity line = world.createEntity("Shore");
	SplineComponent spline;
	spline.controlPoints = { { 0.0f, 0.0f, 0.0f }, { 4.0f, 0.0f, 0.0f } };
	reg.emplace<SplineComponent>(line, spline);

	ContextBits bits;
	AppContext ctx = bits.make(world, undo);
	Panel p{ ctx, world, line };
	ImGui::GetIO().AddMousePosEvent(float(W) - 2.0f, float(H) - 2.0f);
	he_ui::Image img;
	for (int i = 0; i < 4; ++i) frame(p, false, false, i == 3 ? &img : nullptr);
	REQUIRE(img.valid());
	if (const char* dir = std::getenv("HE_UI_DUMP_DIR"); dir && *dir)
		he_ui::writeBmp(img, std::string(dir) + "/inspector-spline.bmp");

	const float leftX = 10.0f + ImGui::GetStyle().WindowPadding.x + 6.0f;
	// A switch sits in the control column now, right of its name.
	const float closedX = 10.0f + ImGui::GetStyle().WindowPadding.x + 180.0f;
	REQUIRE(p.splineClosed != 0);
	const float closedY = yOf(p, p.splineClosed, closedX);
	REQUIRE_MESSAGE(closedY > 0.0f, "an entity with a SplineComponent has no Closed switch on the panel");

	REQUIRE_FALSE(reg.get<SplineComponent>(line).closed);
	REQUIRE_FALSE(undo.canUndo());
	clickAt(p, closedX, closedY);
	CHECK(reg.get<SplineComponent>(line).closed);
	CHECK(undo.canUndo());
	CHECK(reg.get<SplineComponent>(line).controlPoints.size() == 2);   // nothing else moved

	// "Add Point" carries on along the last segment (0 -> 4 on X, so the next is 8).
	const float plusY = yOf(p, p.splinePlus, leftX);
	REQUIRE_MESSAGE(plusY > 0.0f, "the Add Point button is not on the panel");
	const size_t depth = undo.undoDepth();
	clickAt(p, leftX, plusY);
	REQUIRE(reg.get<SplineComponent>(line).controlPoints.size() == 3);
	CHECK(reg.get<SplineComponent>(line).controlPoints[2].x == doctest::Approx(8.0f));
	CHECK(undo.undoDepth() == depth + 1);

	// Remove on the first row takes the first point.
	for (int i = 0; i < 3; ++i) frame(p, false);
	// Remove sits at the right end of the "Point 1" heading row.
	float removeX = -1.0f, removeY = -1.0f;
	for (float x = float(W) - 20.0f; x > leftX && removeY < 0.0f; x -= 8.0f)
		if ((removeY = yOf(p, p.splineRemove0, x)) > 0.0f) removeX = x;
	REQUIRE_MESSAGE(removeY > 0.0f, "the first point row has no Remove button");
	clickAt(p, removeX, removeY);
	REQUIRE(reg.get<SplineComponent>(line).controlPoints.size() == 2);
	CHECK(reg.get<SplineComponent>(line).controlPoints[0].x == doctest::Approx(4.0f));
	CHECK(undo.undoDepth() == depth + 2);

	// Back through all three: the removed point, the added one, the closed flag.
	auto splineNow = [&]() -> const SplineComponent& {
		return reg.get<SplineComponent>(reg.view<SplineComponent>().front());
	};
	REQUIRE(undo.undo());
	CHECK(splineNow().controlPoints.size() == 3);
	CHECK(splineNow().controlPoints[0].x == doctest::Approx(0.0f));
	REQUIRE(undo.undo());
	CHECK(splineNow().controlPoints.size() == 2);
	CHECK(splineNow().closed);
	REQUIRE(undo.undo());
	CHECK_FALSE(splineNow().closed);
}

TEST_CASE("inspector ui: a component header's right-click menu copies, resets and pastes the component")
{
	Harness harness;
	HorizonWorld world;
	EditorUndo   undo;
	undo.setWorld(&world);
	auto& reg = world.registry();

	const Entity lamp = world.createEntity("Lamp");
	reg.emplace<TransformComponent>(lamp);
	LightComponent light; light.intensity = 7.5f; light.range = 42.0f;
	reg.emplace<LightComponent>(lamp, light);

	ContextBits bits;
	AppContext ctx = bits.make(world, undo);
	Panel p{ ctx, world, lamp };
	ImGui::GetIO().AddMousePosEvent(float(W) - 2.0f, float(H) - 2.0f);
	for (int i = 0; i < 4; ++i) frame(p, false);

	// The clipboard starts out holding no component.
	ImGui::SetClipboardText("");
	CHECK(InspectorPanel::clipboardComponentKey().empty());

	// Find the "Light" header by its id, walking down the middle.
	const float midX = 10.0f + (float(W) - 20.0f) * 0.5f;
	REQUIRE(p.lightHeader != 0);
	const float headerY = yOf(p, p.lightHeader, midX);
	REQUIRE_MESSAGE(headerY > 0.0f, "the Light header is not under the pointer anywhere");

	// ── Right-click: the menu opens, with four entries ──
	clickAt(p, midX, headerY, /*rightButton=*/true);
	REQUIRE(popupOpen());
	// The popup hangs off the pointer; its entries are below and to the right.
	const std::vector<Row> items = itemsBelow(p, midX + 40.0f, headerY + 2.0f, headerY + 140.0f);
	REQUIRE_MESSAGE(items.size() >= 4, "found " << items.size() << " items in the header menu");
	const Row copyItem  = items[0];   // Copy Component
	const Row pasteItem = items[1];   // Paste Component Values (greyed: nothing to paste yet)
	const Row resetItem = items[2];   // Reset to Default
	// items[3] is Remove Component, left alone here.

	// ── Copy: the clipboard now names the light, the world is untouched ──
	clickAt(p, midX + 40.0f, copyItem.yMid);
	CHECK_FALSE(popupOpen());
	CHECK(InspectorPanel::clipboardComponentKey() == "light");
	CHECK(reg.get<LightComponent>(lamp).intensity == doctest::Approx(7.5f));
	CHECK_FALSE(undo.canUndo());   // a copy changes nothing, so it is no step

	// ── Reset: the values are the defaults, in one undo step ──
	clickAt(p, midX, headerY, /*rightButton=*/true);
	REQUIRE(popupOpen());
	clickAt(p, midX + 40.0f, resetItem.yMid);
	CHECK_FALSE(popupOpen());
	CHECK(reg.get<LightComponent>(lamp).intensity == doctest::Approx(LightComponent{}.intensity));
	CHECK(reg.get<LightComponent>(lamp).range     == doctest::Approx(LightComponent{}.range));
	CHECK(reg.all_of<TransformComponent>(lamp));   // only the one component
	CHECK(undo.canUndo());

	// ── Paste Component Values: the copied 7.5 / 42 are back ──
	clickAt(p, midX, headerY, /*rightButton=*/true);
	REQUIRE(popupOpen());
	clickAt(p, midX + 40.0f, pasteItem.yMid);
	CHECK_FALSE(popupOpen());
	CHECK(reg.get<LightComponent>(lamp).intensity == doctest::Approx(7.5f));
	CHECK(reg.get<LightComponent>(lamp).range     == doctest::Approx(42.0f));

	// The clipboard text is the serializer's envelope, so it also reads back
	// through the serializer alone — what a second editor would do with it.
	const char* text = ImGui::GetClipboardText();
	REQUIRE(text != nullptr);
	CHECK(SceneSerializer::componentKeyOfText(text) == "light");
	HorizonWorld other;
	const Entity twin = other.createEntity("Twin");
	CHECK(SceneSerializer{}.importComponentText(other, twin, text));
	CHECK(other.registry().get<LightComponent>(twin).intensity == doctest::Approx(7.5f));

	he_ui::Image img;
	ImGui::GetIO().AddMousePosEvent(float(W) - 2.0f, float(H) - 2.0f);
	for (int i = 0; i < 3; ++i) frame(p, false, false, i == 2 ? &img : nullptr);
	if (const char* dir = std::getenv("HE_UI_DUMP_DIR"); dir && *dir)
		he_ui::writeBmp(img, std::string(dir) + "/inspector-lamp-after.bmp");
}

TEST_CASE("inspector ui: the Replication section is on the panel, and its menu copies and resets by the scene key")
{
	// The section is the anti-cheat plan's precondition (docs/anti-cheat-plan.md
	// §6.2.1): a place in the Details panel where maxSpeed can be typed. One
	// header with a working Copy / Reset proves the whole chain — the section
	// draws, its label is in the prefab-key table, and that key is one the
	// serializer exports and resets — the way the Light test above does.
	Harness harness;
	HorizonWorld world;
	EditorUndo   undo;
	undo.setWorld(&world);
	auto& reg = world.registry();

	const Entity player = world.createEntity("Player");
	reg.emplace<TransformComponent>(player);
	NetworkComponent nc;
	nc.relevanceRadius    = 80.0f;
	nc.replicateTransform = false;
	nc.maxSpeed           = 7.0f;
	nc.maxVerticalSpeed   = 3.0f;
	reg.emplace<NetworkComponent>(player, nc);

	ContextBits bits;
	AppContext ctx = bits.make(world, undo);
	Panel p{ ctx, world, player };
	ImGui::GetIO().AddMousePosEvent(float(W) - 2.0f, float(H) - 2.0f);
	he_ui::Image img;
	for (int i = 0; i < 4; ++i) frame(p, false, false, i == 3 ? &img : nullptr);
	REQUIRE(img.valid());
	if (const char* dir = std::getenv("HE_UI_DUMP_DIR"); dir && *dir)
		he_ui::writeBmp(img, std::string(dir) + "/inspector-replication.bmp");

	// The header is there, under the pointer somewhere down the middle.
	const float midX = 10.0f + (float(W) - 20.0f) * 0.5f;
	REQUIRE(p.networkHeader != 0);
	const float headerY = yOf(p, p.networkHeader, midX);
	REQUIRE_MESSAGE(headerY > 0.0f, "the Replication header is not under the pointer anywhere");

	ImGui::SetClipboardText("");
	clickAt(p, midX, headerY, /*rightButton=*/true);
	REQUIRE(popupOpen());
	const std::vector<Row> items = itemsBelow(p, midX + 40.0f, headerY + 2.0f, headerY + 140.0f);
	REQUIRE_MESSAGE(items.size() >= 4, "found " << items.size() << " items in the header menu");
	const Row copyItem  = items[0];
	const Row resetItem = items[2];

	// ── Copy: the clipboard names the component by its scene key ──
	clickAt(p, midX + 40.0f, copyItem.yMid);
	CHECK_FALSE(popupOpen());
	CHECK(InspectorPanel::clipboardComponentKey() == "network");
	const char* text = ImGui::GetClipboardText();
	REQUIRE(text != nullptr);
	// And what it carries is the authored config, without a session id.
	HorizonWorld other;
	const Entity twin = other.createEntity("Twin");
	CHECK(SceneSerializer{}.importComponentText(other, twin, text));
	{
		const auto& t = other.registry().get<NetworkComponent>(twin);
		CHECK(t.maxSpeed         == doctest::Approx(7.0f));
		CHECK(t.maxVerticalSpeed == doctest::Approx(3.0f));
		CHECK(t.relevanceRadius  == doctest::Approx(80.0f));
		CHECK_FALSE(t.replicateTransform);
		CHECK(t.netId == 0u);
	}

	// ── Reset: back to the defaults (0 = unchecked), as one undo step ──
	REQUIRE_FALSE(undo.canUndo());
	clickAt(p, midX, headerY, /*rightButton=*/true);
	REQUIRE(popupOpen());
	clickAt(p, midX + 40.0f, resetItem.yMid);
	CHECK_FALSE(popupOpen());
	{
		const auto& r = reg.get<NetworkComponent>(player);
		CHECK(r.maxSpeed         == doctest::Approx(NetworkComponent{}.maxSpeed));
		CHECK(r.maxVerticalSpeed == doctest::Approx(NetworkComponent{}.maxVerticalSpeed));
		CHECK(r.relevanceRadius  == doctest::Approx(NetworkComponent{}.relevanceRadius));
		CHECK(r.replicateTransform == NetworkComponent{}.replicateTransform);
	}
	CHECK(reg.all_of<TransformComponent>(player));
	CHECK(undo.canUndo());
	REQUIRE(undo.undo());
	// Undo restores the world by clear + reload, so every handle is re-minted
	// and `player` is stale (entt would assert on it). Find the entity again
	// by the component it carries — and check it IS the same one by name.
	const auto restored = reg.view<NetworkComponent>();
	REQUIRE(restored.size() == 1);
	const Entity playerAgain = restored.front();
	CHECK(reg.get<NameComponent>(playerAgain).name == "Player");
	CHECK(reg.get<NetworkComponent>(playerAgain).maxSpeed         == doctest::Approx(7.0f));
	CHECK(reg.get<NetworkComponent>(playerAgain).maxVerticalSpeed == doctest::Approx(3.0f));
}

TEST_CASE("inspector ui: Replicates is one click on any entity, and switching it off keeps the settings")
{
	// The switch the whole feature was asked for (docs/gameplay-replication-plan.md
	// §8.1): "as easy as ticking Replicates in the Details panel". So the test
	// is the gesture, on an entity that has NO NetworkComponent at all — which
	// is every entity in every scene ever authored.
	Harness harness;
	HorizonWorld world;
	EditorUndo   undo;
	undo.setWorld(&world);
	auto& reg = world.registry();

	const Entity crate = world.createEntity("Crate");
	reg.emplace<TransformComponent>(crate);
	REQUIRE_FALSE(reg.all_of<NetworkComponent>(crate));

	ContextBits bits;
	AppContext ctx = bits.make(world, undo);
	Panel p{ ctx, world, crate };
	ImGui::GetIO().AddMousePosEvent(float(W) - 2.0f, float(H) - 2.0f);
	he_ui::Image img;
	for (int i = 0; i < 4; ++i) frame(p, false, false, i == 3 ? &img : nullptr);
	REQUIRE(img.valid());
	if (const char* dir = std::getenv("HE_UI_DUMP_DIR"); dir && *dir)
		he_ui::writeBmp(img, std::string(dir) + "/inspector-replicates-off.bmp");

	// The category is on the panel although the component is not — that is the
	// difference from every other section, and it is the whole point.
	const float midX = 10.0f + (float(W) - 20.0f) * 0.5f;
	REQUIRE(p.networkHeader != 0);
	REQUIRE_MESSAGE(yOf(p, p.networkHeader, midX) > 0.0f,
	                "an entity without a NetworkComponent has no Replication header");

	// One click on the box, down the left edge like the Active test.
	const float leftX = 10.0f + ImGui::GetStyle().WindowPadding.x + 180.0f;   // control column: the name is on the left
	REQUIRE(p.replicatesBox != 0);
	const float boxY = yOf(p, p.replicatesBox, leftX);
	REQUIRE_MESSAGE(boxY > 0.0f, "the Replicates box is not under the pointer anywhere");

	REQUIRE_FALSE(undo.canUndo());
	clickAt(p, leftX, boxY);
	// A component appeared, switched on, with the defaults — nothing else was
	// asked of the user, which is the promise.
	REQUIRE(reg.all_of<NetworkComponent>(crate));
	{
		const auto& nc = reg.get<NetworkComponent>(crate);
		CHECK(nc.replicates);
		CHECK(nc.relevanceRadius == doctest::Approx(NetworkComponent{}.relevanceRadius));
		CHECK(nc.replicateTransform == NetworkComponent{}.replicateTransform);
		CHECK(nc.netId == 0u);   // the session hands that out, not the editor
	}
	CHECK(undo.canUndo());

	// Now the rows below it exist, so author one …
	reg.get<NetworkComponent>(crate).relevanceRadius = 42.0f;
	for (int i = 0; i < 3; ++i) frame(p, false);

	// … and switch it back off. The component STAYS with the authored radius:
	// that is what makes a second click a restore rather than a re-setup.
	const float boxY2 = yOf(p, p.replicatesBox, leftX);
	REQUIRE(boxY2 > 0.0f);
	clickAt(p, leftX, boxY2);
	REQUIRE(reg.all_of<NetworkComponent>(crate));
	{
		const auto& nc = reg.get<NetworkComponent>(crate);
		CHECK_FALSE(nc.replicates);
		CHECK(nc.relevanceRadius == doctest::Approx(42.0f));
	}

	// And on again: the radius is still 42, not the default.
	const float boxY3 = yOf(p, p.replicatesBox, leftX);
	REQUIRE(boxY3 > 0.0f);
	clickAt(p, leftX, boxY3);
	{
		const auto& nc = reg.get<NetworkComponent>(crate);
		CHECK(nc.replicates);
		CHECK(nc.relevanceRadius == doctest::Approx(42.0f));
	}

	// Undo all the way back past the first click: the component that the very
	// first tick brought into being is gone again. Undo restores the world by
	// clear + reload, so the handle is re-minted and the entity is found by
	// what it carries rather than by `crate`.
	while (undo.canUndo() && !reg.view<NetworkComponent>().empty())
		REQUIRE(undo.undo());
	CHECK(reg.view<NetworkComponent>().empty());
	const auto named = reg.view<NameComponent>();
	bool foundCrate = false;
	for (const Entity e : named) if (reg.get<NameComponent>(e).name == "Crate") foundCrate = true;
	CHECK_MESSAGE(foundCrate, "undo took the entity with it, not just the component");
}

TEST_CASE("inspector ui: Reset to Default on the Replication header cannot switch an entity on")
{
	// The category is drawn for every entity, so its right-click menu is too —
	// and Reset to Default is the one item there that WRITES. On an entity with
	// no NetworkComponent it must do nothing: a reset that emplaced the default
	// would put the entity on the wire (replicates defaults to true) with a
	// menu item nobody reads as "start replicating".
	Harness harness;
	HorizonWorld world;
	EditorUndo   undo;
	undo.setWorld(&world);
	auto& reg = world.registry();

	const Entity crate = world.createEntity("Crate");
	reg.emplace<TransformComponent>(crate);

	ContextBits bits;
	AppContext ctx = bits.make(world, undo);
	Panel p{ ctx, world, crate };
	ImGui::GetIO().AddMousePosEvent(float(W) - 2.0f, float(H) - 2.0f);
	for (int i = 0; i < 4; ++i) frame(p, false);

	const float midX = 10.0f + (float(W) - 20.0f) * 0.5f;
	const float headerY = yOf(p, p.networkHeader, midX);
	REQUIRE(headerY > 0.0f);
	clickAt(p, midX, headerY, /*rightButton=*/true);
	REQUIRE(popupOpen());
	const std::vector<Row> items = itemsBelow(p, midX + 40.0f, headerY + 2.0f, headerY + 140.0f);
	REQUIRE_MESSAGE(items.size() >= 3, "found " << items.size() << " items in the header menu");
	clickAt(p, midX + 40.0f, items[2].yMid);   // Reset to Default
	CHECK_FALSE(popupOpen());
	CHECK_FALSE(reg.all_of<NetworkComponent>(crate));

	// Remove Component is not offered at all while there is nothing to remove —
	// the three items above are Copy, Paste and Reset, and no separator + Remove
	// below them.
	CHECK(items.size() <= 3);
}

TEST_CASE("inspector ui: the component list names Replication only where there is one")
{
	// The silent side of the same section. The class tab's component tree asks
	// "what does this entity HAVE" — and the category every entity is offered
	// must not turn into a component every entity owns.
	Harness harness;
	HorizonWorld world;
	EditorUndo   undo;
	undo.setWorld(&world);
	auto& reg = world.registry();

	const Entity bare = world.createEntity("Bare");
	reg.emplace<TransformComponent>(bare);
	const Entity shared = world.createEntity("Shared");
	reg.emplace<TransformComponent>(shared);
	reg.emplace<NetworkComponent>(shared);

	ContextBits bits;
	AppContext ctx = bits.make(world, undo);

	auto has = [&](Entity e, const char* label) {
		std::vector<std::string> names;
		InspectorPanel::listComponents(ctx, world, e, names);
		for (const std::string& n : names) if (n == label) return true;
		return false;
	};
	CHECK_FALSE(has(bare, "Replication"));
	CHECK(has(shared, "Replication"));
	// The old label is gone for good — a caller still asking for it would get
	// a silent no-op rather than a compile error, so the test says it.
	CHECK_FALSE(has(shared, "Network"));

	// And the label the prefab sync speaks still points at the scene key that
	// every .hescene on disk was written with.
	const char* key = InspectorPanel::componentKeyForLabel("Replication");
	REQUIRE(key != nullptr);
	CHECK(std::string(key) == "network");
	CHECK(InspectorPanel::componentKeyForLabel("Network") == nullptr);
}

// ── Add Component: grouped, searchable, keyboard-complete ────────────────────
// The menu used to be twenty-eight rows in no order. Now it is seven groups
// with a search box above them, and the search has a keyboard ending: type,
// Enter, added. This drives the real menu (InspectorPanel::addComponentMenu)
// inside a popup, reads the rows the pointer finds, types into the box and
// reads the world afterwards.
namespace
{
	// The Add Component popup's own window, as of the last frame that drew it —
	// so a scan can tell its rows from those of a group's submenu.
	ImGuiWindow* s_menuPopup = nullptr;

	// One frame of a window that holds the Add Component popup. `open` asks
	// for the popup on this frame; the menu draws for as long as ImGui keeps
	// it open. Returns what the menu reported.
	bool menuFrame(HorizonWorld& world, Entity entity, EditorUndo* undo, bool open,
	               bool leftDown = false, he_ui::Image* shot = nullptr)
	{
		ImGuiIO& io = ImGui::GetIO();
		io.AddMouseButtonEvent(ImGuiMouseButton_Left, leftDown);
		ImGui::NewFrame();
		ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f));
		ImGui::SetNextWindowSize(ImVec2(float(W) - 20.0f, float(H) - 20.0f));
		ImGui::Begin("Details");
		if (open) ImGui::OpenPopup("##add_component");
		bool added = false;
		if (ImGui::BeginPopup("##add_component"))
		{
			s_menuPopup = ImGui::GetCurrentWindow();
			added = InspectorPanel::addComponentMenu(world, entity, undo);
			ImGui::EndPopup();
		}
		ImGui::End();
		EditorWidgets::drawQueuedHelp();
		ImGui::Render();
		if (shot) *shot = he_ui::rasterize(ImGui::GetDrawData(), W, H);
		return added;
	}

	// The distinct hoverable ids down a column of the open popup, top to
	// bottom — the same reading the header-menu tests take. Only the popup's
	// own rows count: hovering an enabled group opens its submenu, and a row
	// the pointer finds in there belongs to the group, not to this list.
	std::vector<ImGuiID> menuRowsAt(HorizonWorld& world, Entity entity, float x)
	{
		std::vector<ImGuiID> rows;
		ImGuiID last = 0;
		for (float y = 12.0f; y < float(H) - 12.0f; y += 2.0f)
		{
			ImGui::GetIO().AddMousePosEvent(x, y);
			menuFrame(world, entity, nullptr, false);
			menuFrame(world, entity, nullptr, false);
			const ImGuiID id = GImGui->HoveredWindow == s_menuPopup ? ImGui::GetHoveredID() : 0;
			if (id == 0 || id == last) { if (id == 0) last = 0; continue; }
			rows.push_back(id);
			last = id;
		}
		return rows;
	}
}

TEST_CASE("inspector ui: Add Component is grouped, and a typed search ends on Enter")
{
	Harness harness;
	HorizonWorld world;
	EditorUndo   undo;
	undo.setWorld(&world);
	auto& reg = world.registry();

	const Entity crate = world.createEntity("Crate");
	reg.emplace<TransformComponent>(crate);
	// Nothing to paste: with a component on the clipboard the menu grows a
	// "Paste Component (…)" row above the groups. On Windows ImGui's clipboard
	// is the system's and outlives the context, so a Copy in an earlier case
	// would otherwise leak that row into this one.
	ImGui::SetClipboardText("");

	// Room to the right of the popup for a group's submenu, as in the editor.
	// On a 420-wide display the widest one (Animation) fits on neither side,
	// and ImGui then lays it over the popup itself — right over the rows the
	// scan below reads. The shots still take the left W×H.
	ImGuiIO& io = ImGui::GetIO();
	io.DisplaySize.x = 2.0f * float(W);

	// The popup opens at the pointer, so the pointer sits near the window's
	// top-left corner: a popup opened at the bottom-right would be pushed back
	// inside the display and its rows would be anywhere.
	io.AddMousePosEvent(40.0f, 40.0f);
	for (int i = 0; i < 3; ++i) menuFrame(world, crate, &undo, false);

	// ── Open: seven groups, not twenty-eight rows ──
	menuFrame(world, crate, &undo, true);
	menuFrame(world, crate, &undo, false);
	REQUIRE(popupOpen());
	he_ui::Image grouped;
	menuFrame(world, crate, &undo, false, false, &grouped);
	REQUIRE(grouped.valid());
	if (const char* dir = std::getenv("HE_UI_DUMP_DIR"); dir && *dir)
		he_ui::writeBmp(grouped, std::string(dir) + "/inspector-add-component.bmp");

	// The popup hangs at the pointer's position when it opened, so its rows
	// are found in a column just inside its left edge.
	// Transform is on the entity already but Transform 2D is not, so all seven
	// groups have something to offer. Animation is one of them even without a
	// skeleton: the skeleton rows in it are greyed, but Sequence Player goes on
	// any entity, so the group opens like the others. The rows are asked for by
	// name — the search box and each group, and no component row, which would
	// mean the flat list is back.
	const std::vector<ImGuiID> rows = menuRowsAt(world, crate, 70.0f);
	REQUIRE(popupOpen());
	REQUIRE(s_menuPopup != nullptr);
	auto found = [&](const char* label) {
		const ImGuiID id = s_menuPopup->GetID(label);
		return std::find(rows.begin(), rows.end(), id) != rows.end();
	};
	CHECK(found("##add_component_filter"));
	for (const char* group : { "Transform", "Rendering", "Physics", "Animation",
	                           "Gameplay", "Navigation", "Audio" })
		CHECK_MESSAGE(found(group), "group " << std::string(group) << " is not in the grouped menu");
	CHECK_FALSE(found("Mesh"));
	CHECK_FALSE(found("Sequence Player"));
	CHECK_MESSAGE(rows.size() == 8, "found " << rows.size() << " rows in the grouped menu");

	// ── Type "camera r" ──
	// The box has focus when the popup opens; the scan above hovered the
	// groups, though, and a submenu that opens takes the focus with it (as it
	// would for a user who wandered over a group), so click the box first —
	// it is the first row, just under the popup's top edge.
	// The rows give way to the hits; Enter takes the first. "camera r" is
	// what it takes to make that Camera Rig: a bare "rig" finds Rigid Body
	// first, Physics being the earlier group — which is the rule working, not
	// failing. A rig brings its Camera along, in one undo step.
	CHECK_FALSE(reg.all_of<CameraRigComponent>(crate));
	CHECK_FALSE(reg.all_of<CameraComponent>(crate));
	io.AddMousePosEvent(150.0f, 60.0f);
	menuFrame(world, crate, &undo, false);
	menuFrame(world, crate, &undo, false);
	menuFrame(world, crate, &undo, false, /*leftDown=*/true);
	menuFrame(world, crate, &undo, false);
	REQUIRE(popupOpen());
	io.AddInputCharactersUTF8("camera r");
	menuFrame(world, crate, &undo, false);
	menuFrame(world, crate, &undo, false);
	REQUIRE(popupOpen());
	io.AddKeyEvent(ImGuiKey_Enter, true);
	bool added = menuFrame(world, crate, &undo, false);
	io.AddKeyEvent(ImGuiKey_Enter, false);
	added = menuFrame(world, crate, &undo, false) || added;
	CHECK(added);
	CHECK(reg.all_of<CameraRigComponent>(crate));
	CHECK(reg.all_of<CameraComponent>(crate));
	CHECK_FALSE(reg.all_of<RigidBodyComponent>(crate));
	CHECK(undo.canUndo());
	// The popup closed with the add — one Enter, one component, back to the panel.
	menuFrame(world, crate, &undo, false);
	CHECK_FALSE(popupOpen());

	// ── Opened again: the rig is on the entity, so Gameplay still has rows
	// (Movement, Script…) but a search for "rig" now finds nothing to add.
	menuFrame(world, crate, &undo, true);
	menuFrame(world, crate, &undo, false);
	REQUIRE(popupOpen());
	io.AddInputCharactersUTF8("camera rig");
	menuFrame(world, crate, &undo, false);
	io.AddKeyEvent(ImGuiKey_Enter, true);
	added = menuFrame(world, crate, &undo, false);
	io.AddKeyEvent(ImGuiKey_Enter, false);
	added = menuFrame(world, crate, &undo, false) || added;
	CHECK_FALSE(added);
	CHECK(popupOpen());   // nothing matched, nothing closed
	he_ui::Image empty;
	menuFrame(world, crate, &undo, false, false, &empty);
	if (const char* dir = std::getenv("HE_UI_DUMP_DIR"); dir && *dir)
		he_ui::writeBmp(empty, std::string(dir) + "/inspector-add-component-nomatch.bmp");
}

// ── The engine water material on the panel (Thema 152, slot count Thema 206 Schritt 6) ──
// Engine/Materials/Water.hasset packs sixteen float slots into fourteen named graph
// parameters (most of them Vec4s; Surface and ShallowWater bundle four floats each
// under one name). What the Details panel owes it: every one of the fourteen names on
// the panel, and every one an edit of THIS entity (an override), not of the shared
// engine asset. Driven like the cases above, in a window tall enough for the whole
// Material section, edited bottom-up because an edit adds a "Reset to material
// default" button under its row and moves everything below.
#ifdef HE_EDITOR_DEPS_DIR
TEST_CASE("inspector ui: the engine water material shows all its parameters, and each one edits this entity")
{
	Harness harness;
	constexpr int TW = 420, TH = 2400;
	ImGui::GetIO().DisplaySize = ImVec2(float(TW), float(TH));

	namespace fs = std::filesystem;
	const fs::path scratch = fs::temp_directory_path() /
		("he_insp_water_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
	fs::create_directories(scratch);
	struct Cleanup { fs::path p; ~Cleanup() { std::error_code ec; fs::remove_all(p, ec); } } cleanup{ scratch };

	ContentManager cm(scratch.string());
	cm.setEngineContentRoot((fs::path(HE_EDITOR_DEPS_DIR) / "EngineContent").string());
	const HE::UUID waterId = cm.loadAsset("Engine/Materials/Water.hasset");
	REQUIRE(waterId == HE::kEngineWaterMaterialId);
	std::vector<float> sharedBefore;
	std::set<std::string> names;
	{
		const MaterialAsset* m = cm.getMaterial(waterId);
		REQUIRE(m);
		sharedBefore = m->shaderParamData;
		names.insert(m->graphParamNames.begin(), m->graphParamNames.end());
	}
	REQUIRE(names.size() == 15);        // the 14 knobs and the Flow knob (the engine sets its z/w per frame)

	// Selectable without any setup: the material slot's picker lists it
	// (EditorWidgets → HcEditorUtil::listAssets, the same scan the panel runs).
	bool listed = false;
	for (const HcEditorUtil::ClassRef& r : HcEditorUtil::listAssets(&cm, HE::AssetType::Material))
		listed = listed || r.path == "Engine/Materials/Water.hasset";
	CHECK(listed);

	HorizonWorld world;
	EditorUndo   undo;
	undo.setWorld(&world);
	auto& reg = world.registry();
	const Entity lake = world.createEntity("Lake");
	reg.emplace<TransformComponent>(lake);
	MaterialComponent mc;
	mc.materialAssetId = waterId;
	reg.emplace<MaterialComponent>(lake, mc);

	ContextBits bits;
	AppContext ctx = bits.make(world, undo);
	ctx.contentManager = &cm;

	// The two buttons that frame the parameter rows: the material's last
	// control above them, and the Save button below. CollapsingHeader opens no
	// id scope, so their ids are the window's.
	ImGuiID texSlotBtn = 0, saveBtn = 0;
	auto tallFrame = [&](bool left, he_ui::Image* shot = nullptr) -> ImGuiID {
		ImGuiIO& io = ImGui::GetIO();
		io.AddMouseButtonEvent(ImGuiMouseButton_Left, left);
		ImGui::NewFrame();
		ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f));
		ImGui::SetNextWindowSize(ImVec2(float(TW) - 20.0f, float(TH) - 20.0f));
		ImGui::Begin("Details");
		texSlotBtn = ImGui::GetID("+ Texture Slot");
		saveBtn    = ImGui::GetID("Save Material");
		InspectorPanel::renderFor(ctx, world, lake, &undo);
		ImGui::End();
		EditorWidgets::drawQueuedHelp();
		const ImGuiID hovered = ImGui::GetHoveredID();
		ImGui::Render();
		if (shot) *shot = he_ui::rasterize(ImGui::GetDrawData(), TW, TH);
		return hovered;
	};
	auto idAtT = [&](float x, float y) {
		ImGui::GetIO().AddMousePosEvent(x, y);
		tallFrame(false);
		return tallFrame(false);
	};

	ImGui::GetIO().AddMousePosEvent(float(TW) - 2.0f, float(TH) - 2.0f);
	he_ui::Image img;
	for (int i = 0; i < 4; ++i) tallFrame(false, i == 3 ? &img : nullptr);
	REQUIRE(img.valid());
	if (const char* dir = std::getenv("HE_UI_DUMP_DIR"); dir && *dir)
		he_ui::writeBmp(img, std::string(dir) + "/inspector-water.bmp");

	// Down the panel at the first field's x, item by item.
	const float x = 10.0f + ImGui::GetStyle().WindowPadding.x + 210.0f;
	struct Item { ImGuiID id; float y; };
	std::vector<Item> items;
	{
		ImGuiID last = 0;
		for (float y = 12.0f; y < float(TH) - 12.0f; y += 2.0f)
		{
			ImGuiID id = idAtT(x, y);
			// The two buttons sit at the panel's left edge, under the control column.
			if (id == 0) id = idAtT(x - 170.0f, y);
			if (id != 0 && id != last) items.push_back({ id, y + 3.0f });
			last = id;
		}
	}
	int texAt = -1, saveAt = -1;
	for (int i = 0; i < static_cast<int>(items.size()); ++i)
	{
		if (items[i].id == texSlotBtn) texAt = i;
		if (items[i].id == saveBtn)    saveAt = i;
	}
	REQUIRE_MESSAGE(texAt >= 0, "'+ Texture Slot' not found on the panel");
	REQUIRE_MESSAGE(saveAt > texAt, "'Save Material' not found below the texture slots");
	// Every parameter is a row of its own between the two — fourteen controls.
	CHECK(saveAt - texAt - 1 == static_cast<int>(names.size()));

	// Edit each one, last row first: press on its first field, drag right, let go.
	for (int i = saveAt - 1; i > texAt; --i)
	{
		const float y = items[static_cast<size_t>(i)].y;
		ImGuiIO& io = ImGui::GetIO();
		io.AddMousePosEvent(x, y);
		tallFrame(false); tallFrame(false);
		tallFrame(true);
		io.AddMousePosEvent(x + 25.0f, y);
		tallFrame(true);
		io.AddMousePosEvent(x + 60.0f, y);
		tallFrame(true);
		tallFrame(false); tallFrame(false);
	}

	const MaterialComponent& after = reg.get<MaterialComponent>(lake);
	std::set<std::string> edited;
	for (const MaterialParamOverride& ov : after.paramOverrides) edited.insert(ov.name);
	CHECK(edited == names);
	// …and the shared engine asset did not move: overrides are per entity.
	CHECK(cm.getMaterial(waterId)->shaderParamData == sharedBefore);

	// The overrides survive the scene file, by name.
	const fs::path scene = scratch / "lake.hescene";
	SceneSerializer ser;
	REQUIRE(ser.save(world, scene, SerializeFormat::JSON));
	HorizonWorld loaded;
	REQUIRE(ser.load(loaded, scene, SerializeFormat::JSON));
	std::set<std::string> reloaded;
	for (auto [le, lm] : loaded.registry().view<MaterialComponent>().each())
	{
		CHECK(lm.materialAssetId == waterId);
		for (const MaterialParamOverride& ov : lm.paramOverrides)
		{
			reloaded.insert(ov.name);
			for (const MaterialParamOverride& want : after.paramOverrides)
				if (want.name == ov.name)
					for (int c = 0; c < 4; ++c) CHECK(ov.value[c] == doctest::Approx(want.value[c]));
		}
	}
	CHECK(reloaded == names);
}
#endif

// ── The weather's five sound slots (Thema 167) ──────────────────────────────
// Empty, each slot names the engine sound it plays instead, and each one explains
// itself on hover with an entry of its own (the generic "click to pick or drop"
// line would say the same for all five). Hovered for a moment, F1 then opens THAT
// slot's reference entry, which is how the test can tell which tooltip was queued.
TEST_CASE("inspector ui: each weather sound slot says what it plays and explains itself on hover")
{
	Harness harness;
	constexpr int TW = 420, TH = 1800;
	ImGui::GetIO().DisplaySize = ImVec2(float(TW), float(TH));

	HorizonWorld world;
	EditorUndo   undo;
	undo.setWorld(&world);
	const Entity weather = world.addWeather();

	ContextBits bits;
	AppContext ctx = bits.make(world, undo);

	struct Slot { const char* shown; const char* idSuffix; const char* key; ImGuiID id = 0; float y = -1.0f; };
	Slot slots[] = {
		{ "(default: Rain)",    "wxrain",  "Weather/Rain Sound"    },
		{ "(default: Wind)",    "wxwind",  "Weather/Wind Sound"    },
		{ "(default: Snow)",    "wxsnow",  "Weather/Snow Sound"    },
		{ "(default: Storm)",   "wxstorm", "Weather/Storm Sound"   },
		{ "(default: Thunder)", "thunder", "Weather/Thunder Sound" },
	};

	const char* topic = nullptr;
	auto frame = [&](he_ui::Image* shot = nullptr) -> ImGuiID {
		ImGui::NewFrame();
		ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f));
		ImGui::SetNextWindowSize(ImVec2(float(TW) - 20.0f, float(TH) - 20.0f));
		ImGui::Begin("Details");
		for (Slot& s : slots)
			s.id = ImGui::GetID((std::string(s.shown) + "##" + s.idSuffix).c_str());
		InspectorPanel::renderFor(ctx, world, weather, &undo);
		ImGui::End();
		topic = EditorWidgets::drawQueuedHelp();
		const ImGuiID hovered = ImGui::GetHoveredID();
		ImGui::Render();
		if (shot) *shot = he_ui::rasterize(ImGui::GetDrawData(), TW, TH);
		return hovered;
	};
	auto idAt = [&](float x, float y) {
		ImGui::GetIO().AddMousePosEvent(x, y);
		frame();
		return frame();
	};

	ImGui::GetIO().AddMousePosEvent(float(TW) - 2.0f, float(TH) - 2.0f);
	he_ui::Image img;
	for (int i = 0; i < 4; ++i) frame(i == 3 ? &img : nullptr);
	REQUIRE(img.valid());
	if (const char* dir = std::getenv("HE_UI_DUMP_DIR"); dir && *dir)
		he_ui::writeBmp(img, std::string(dir) + "/inspector-weather.bmp");

	// Down the panel at a point inside the slot buttons (past the label), until every
	// slot's button has been under the pointer. A slot the panel does not draw, or
	// draws under another text, stays at y = -1.
	const float x = 10.0f + ImGui::GetStyle().WindowPadding.x + 210.0f;
	for (float y = 12.0f; y < float(TH) - 12.0f; y += 2.0f)
	{
		const ImGuiID hit = idAt(x, y);
		for (Slot& s : slots)
			if (hit == s.id && s.y < 0.0f) s.y = y;
	}
	for (const Slot& s : slots)
		REQUIRE_MESSAGE(s.y > 0.0f, s.shown << " is not on the Weather panel");

	for (const Slot& s : slots)
	{
		CAPTURE(std::string(s.key));
		REQUIRE(HE::Ed::Help::findKey(s.key) != nullptr);
		// Rest on the slot (stationary, as ImGui's tooltip flags want), then F1.
		ImGuiIO& io = ImGui::GetIO();
		io.AddMousePosEvent(float(TW) - 2.0f, float(TH) - 2.0f);
		frame(); frame();
		io.AddMousePosEvent(x, s.y);
		for (int i = 0; i < 40; ++i) frame();
		io.AddKeyEvent(ImGuiKey_F1, true);
		frame();
		REQUIRE(topic != nullptr);
		CHECK(std::string(topic) == HE::Ed::Help::referenceTopic(s.key));
		io.AddKeyEvent(ImGuiKey_F1, false);
		frame();
	}
}

TEST_CASE("inspector ui: the Rigid Body section's water rows opt a body out and set its density, each one undo step")
{
    // Thema 179 Schritt 5. Two rows on the component, Affected By Water and Density: they have
    // to be on the panel, a click and a drag have to reach the component, and each has to land
    // as ONE undo step that takes the number back. (How the numbers are saved is
    // test_water_query.cpp's; what they do to a body is test_water_buoyancy.cpp's.)
    Harness harness;
    constexpr int TW = 420, TH = 900;
    ImGui::GetIO().DisplaySize = ImVec2(float(TW), float(TH));

    HorizonWorld world;
    EditorUndo   undo;
    undo.setWorld(&world);
    auto& reg = world.registry();
    Entity crate = world.createEntity("Crate");          // undo remaps handles: re-read after one
    reg.emplace<TransformComponent>(crate);
    RigidBodyComponent rb;
    rb.type = RigidBodyType::Dynamic;
    reg.emplace<RigidBodyComponent>(crate, rb);

    ContextBits bits;
    AppContext ctx = bits.make(world, undo);
    ImGuiID afloatBox = 0, densityDrag = 0;
    auto frame = [&](bool left) -> ImGuiID {
        ImGuiIO& io = ImGui::GetIO();
        io.AddMouseButtonEvent(ImGuiMouseButton_Left, left);
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f));
        ImGui::SetNextWindowSize(ImVec2(float(TW) - 20.0f, float(TH) - 20.0f));
        ImGui::Begin("Details");
        afloatBox = ImGui::GetID("Affected By Water");
        ImGui::PushID("Density##rb");                    // Row::dragFloat: the label scopes its control
        densityDrag = ImGui::GetID("##v");
        ImGui::PopID();
        InspectorPanel::renderFor(ctx, world, crate, &undo);
        ImGui::End();
        EditorWidgets::drawQueuedHelp();
        const ImGuiID hovered = ImGui::GetHoveredID();
        ImGui::Render();
        return hovered;
    };
    auto idAtP = [&](float x, float y) {
        ImGui::GetIO().AddMousePosEvent(x, y);
        frame(false);
        return frame(false);
    };
    auto body = [&]() -> RigidBodyComponent& { return reg.get<RigidBodyComponent>(reg.view<RigidBodyComponent>().front()); };

    ImGui::GetIO().AddMousePosEvent(float(TW) - 2.0f, float(TH) - 2.0f);
    for (int i = 0; i < 4; ++i) frame(false);
    REQUIRE(afloatBox != 0);
    REQUIRE(densityDrag != 0);
    const float xLeft = 10.0f + ImGui::GetStyle().WindowPadding.x + 180.0f;
    const float xMid  = float(TW) * 0.5f;
    auto locate = [&](ImGuiID want, float x, float& yOut) -> bool {
        for (float yy = 12.0f; yy < float(TH) - 12.0f; yy += 2.0f)
            if (idAtP(x, yy) == want) { yOut = yy + 3.0f; return true; }
        return false;
    };

    REQUIRE(body().affectedByWater);
    REQUIRE(body().density == 0.0f);
    REQUIRE_FALSE(undo.canUndo());

    // ── The checkbox: off with one click, one step back ──
    float y = -1.0f;
    REQUIRE_MESSAGE(locate(afloatBox, xLeft, y), "the Rigid Body section has no Affected By Water row on the panel");
    ImGui::GetIO().AddMousePosEvent(xLeft, y);
    frame(false); frame(false); frame(true); frame(false); frame(false);
    CHECK_FALSE(body().affectedByWater);
    CHECK(undo.undoDepth() == 1);
    REQUIRE(undo.undo());
    CHECK(body().affectedByWater);
    crate = reg.view<RigidBodyComponent>().front();          // the restored world has its own handle

    // ── The drag: a density where there was "from mass", the whole drag one step ──
    float yd = -1.0f;
    ImGui::GetIO().AddMousePosEvent(float(TW) - 2.0f, float(TH) - 2.0f);
    for (int i = 0; i < 4; ++i) frame(false);
    REQUIRE_MESSAGE(locate(densityDrag, xMid, yd), "the Rigid Body section has no Density row on the panel");
    ImGui::GetIO().AddMousePosEvent(xMid, yd);
    frame(false); frame(false); frame(true);
    for (int i = 1; i <= 6; ++i)
    {
        ImGui::GetIO().AddMousePosEvent(xMid + 5.0f * static_cast<float>(i), yd);
        frame(true);
    }
    frame(false); frame(false);
    CHECK(body().density > 100.0f);                          // 10 kg/m3 per pixel, to the right
    CHECK(body().density < 600.0f);
    CHECK(undo.undoDepth() == 1);                            // the undo of the checkbox was taken; this is the only entry
    REQUIRE(undo.undo());
    CHECK(body().density == 0.0f);                           // back to "from mass"
}

TEST_CASE("inspector ui: the HUD sections offer the canvas's scale mode and a text's shadow, each one undo step")
{
    Harness harness;
    constexpr int TW = 420, TH = 1300;
    ImGui::GetIO().DisplaySize = ImVec2(float(TW), float(TH));

    HorizonWorld world;
    EditorUndo   undo;
    undo.setWorld(&world);
    auto& reg = world.registry();
    Entity hud = world.createEntity("Hud");
    reg.emplace<UICanvasComponent>(hud);
    reg.emplace<UITextComponent>(hud);
    reg.emplace<UIImageComponent>(hud);

    ContextBits bits;
    AppContext ctx = bits.make(world, undo);
    ImGuiID scaleCombo = 0, shadowBox = 0;
    auto frame = [&](bool left, he_ui::Image* shot = nullptr) -> ImGuiID {
        ImGui::GetIO().AddMouseButtonEvent(ImGuiMouseButton_Left, left);
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f));
        ImGui::SetNextWindowSize(ImVec2(float(TW) - 20.0f, float(TH) - 20.0f));
        ImGui::Begin("Details");
        shadowBox = ImGui::GetID("Shadow##txt");
        ImGui::PushID("Scale Mode##cv");
        scaleCombo = ImGui::GetID("##v");
        ImGui::PopID();
        InspectorPanel::renderFor(ctx, world, hud, &undo);
        ImGui::End();
        EditorWidgets::drawQueuedHelp();
        const ImGuiID hovered = ImGui::GetHoveredID();
        ImGui::Render();
        if (shot) *shot = he_ui::rasterize(ImGui::GetDrawData(), TW, TH);
        return hovered;
    };
    auto idAtP = [&](float x, float y) {
        ImGui::GetIO().AddMousePosEvent(x, y);
        frame(false);
        return frame(false);
    };
    auto click = [&](float x, float y) {
        ImGui::GetIO().AddMousePosEvent(x, y);
        frame(false); frame(false); frame(true); frame(false); frame(false);
    };
    auto locate = [&](ImGuiID want, float x) {
        for (float y = 12.0f; y < float(TH) - 12.0f; y += 2.0f)
            if (idAtP(x, y) == want) return y + 3.0f;
        return -1.0f;
    };
    auto restore = [&] {                                     // undo remaps handles
        REQUIRE(undo.undoDepth() == 1);
        REQUIRE(undo.undo());
        hud = reg.view<UICanvasComponent>().front();
    };
    const float x = 10.0f + ImGui::GetStyle().WindowPadding.x + 180.0f;

    // ── Scale Mode: the list's second entry is Fit Inside ──
    for (int i = 0; i < 4; ++i) frame(false);
    const float yCombo = locate(scaleCombo, x);
    REQUIRE_MESSAGE(yCombo > 0.0f, "the UI Canvas section has no Scale Mode row on the panel");
    click(x, yCombo);
    REQUIRE(popupOpen());
    std::vector<ImGuiID> entries;
    float yFit = -1.0f;
    for (float y = yCombo + 14.0f; y < yCombo + 160.0f && yFit < 0.0f; y += 2.0f)
        if (const ImGuiID id = idAtP(x, y); id && (entries.empty() || entries.back() != id))
        {
            entries.push_back(id);
            if (entries.size() == 2) yFit = y + 4.0f;
        }
    REQUIRE(yFit > 0.0f);
    click(x, yFit);
    CHECK(reg.get<UICanvasComponent>(hud).scaleMode == HE::UICanvasScaleMode::FitInside);
    restore();
    CHECK(reg.get<UICanvasComponent>(hud).scaleMode == HE::UICanvasScaleMode::Stretch);

    // ── Shadow ──
    const float yShadow = locate(shadowBox, x);
    REQUIRE_MESSAGE(yShadow > 0.0f, "the UI Text section has no Shadow row on the panel");
    click(x, yShadow);
    CHECK(reg.get<UITextComponent>(hud).shadow);
    // Every row of the three sections on one picture, the conditional ones too.
    reg.get<UITextComponent>(hud).outlineWidth = 1.5f;
    ImGui::GetIO().AddMousePosEvent(float(TW) - 2.0f, float(TH) - 2.0f);
    he_ui::Image img;
    for (int i = 0; i < 3; ++i) frame(false, i == 2 ? &img : nullptr);
    REQUIRE(img.valid());
    if (const char* dir = std::getenv("HE_UI_DUMP_DIR"); dir && *dir)
        he_ui::writeBmp(img, std::string(dir) + "/inspector-hud.bmp");
    restore();
    CHECK_FALSE(reg.get<UITextComponent>(hud).shadow);
}

TEST_CASE("inspector ui: the Foliage section adds a detail level and gives it the cross card, each one undo step")
{
	// Thema 182 Schritt 3. The layer's detail levels are authored here and nowhere else:
	// Add Level has to be on the panel and put a level halfway to the draw distance,
	// Cross Card on that level's row has to give it the engine's card, each one undo step.
	Harness harness;
	constexpr int TW = 420, TH = 1700;
	ImGui::GetIO().DisplaySize = ImVec2(float(TW), float(TH));

	HorizonWorld world;
	EditorUndo   undo;
	undo.setWorld(&world);
	auto& reg = world.registry();
	const Entity land = world.createEntity("Landscape");
	FoliageComponent fol;
	fol.layers[0].meshAssetId  = HE::kDefaultCubeMeshId;
	fol.layers[0].drawDistance = 80.0f;
	reg.emplace<FoliageComponent>(land, fol);

	ContextBits bits;
	AppContext ctx = bits.make(world, undo);
#ifdef HE_EDITOR_DEPS_DIR
	// The card is an engine file: the click has to make it resident, or the level draws
	// the fallback cube. An unscanned engine folder, as in a headless run: by path.
	const std::filesystem::path content = std::filesystem::temp_directory_path() / "he_test_inspector_foliage_content";
	std::filesystem::create_directories(content);
	ContentManager cm(content.string());
	cm.setEngineContentRoot(std::string(HE_EDITOR_DEPS_DIR) + "/EngineContent");
	ctx.contentManager = &cm;
#endif
	ImGuiID addLevel = 0, crossCard0 = 0;
	auto tallFrame = [&](bool left, he_ui::Image* shot = nullptr) -> ImGuiID {
		ImGuiIO& io = ImGui::GetIO();
		io.AddMouseButtonEvent(ImGuiMouseButton_Left, left);
		ImGui::NewFrame();
		ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f));
		ImGui::SetNextWindowSize(ImVec2(float(TW) - 20.0f, float(TH) - 20.0f));
		ImGui::Begin("Details");
		addLevel = ImGui::GetID("Add Level##fol");
		ImGui::PushID(0);
		crossCard0 = ImGui::GetID("Cross Card##fol");
		ImGui::PopID();
		InspectorPanel::renderFor(ctx, world, land, &undo);
		ImGui::End();
		EditorWidgets::drawQueuedHelp();
		const ImGuiID hovered = ImGui::GetHoveredID();
		ImGui::Render();
		if (shot) *shot = he_ui::rasterize(ImGui::GetDrawData(), TW, TH);
		return hovered;
	};
	auto idAtT = [&](float x, float y) {
		ImGui::GetIO().AddMousePosEvent(x, y);
		tallFrame(false);
		return tallFrame(false);
	};
	auto clickT = [&](float x, float y) {
		ImGui::GetIO().AddMousePosEvent(x, y);
		tallFrame(false);
		tallFrame(false);
		tallFrame(true);
		tallFrame(false);
		tallFrame(false);
	};
	auto findT = [&](ImGuiID wanted, float x) {
		for (float yy = 12.0f; yy < float(TH) - 12.0f; yy += 2.0f)
			if (idAtT(x, yy) == wanted) return yy + 3.0f;
		return -1.0f;
	};
	auto layer = [&]() -> const FoliageLayer& { return reg.get<FoliageComponent>(reg.view<FoliageComponent>().front()).layers[0]; };

	ImGui::GetIO().AddMousePosEvent(float(TW) - 2.0f, float(TH) - 2.0f);
	for (int i = 0; i < 4; ++i) tallFrame(false);
	const float x = 10.0f + ImGui::GetStyle().WindowPadding.x + 6.0f;
	const float addY = findT(addLevel, x);
	REQUIRE_MESSAGE(addY > 0.0f, "the Foliage section has no Add Level button on the panel");

	REQUIRE(layer().lods.empty());
	REQUIRE_FALSE(undo.canUndo());
	clickT(x, addY);
	REQUIRE(layer().lods.size() == 1u);
	CHECK(layer().lods[0].distance == doctest::Approx(40.0f));     // halfway to the 80 m draw distance
	CHECK(layer().lods[0].density == doctest::Approx(1.0f));
	CHECK(layer().lods[0].meshAssetId == HE::UUID{});               // the layer's mesh until one is given
	const size_t depth = undo.undoDepth();
	CHECK(depth >= 1u);

	// The new row's Cross Card button: right of "Level 1", so walk along the row's line.
	float cardX = -1.0f, cardY = -1.0f;
	for (float yy = addY - 260.0f; yy < addY && cardY < 0.0f; yy += 2.0f)
		for (float xx = x; xx < float(TW) - 20.0f && cardY < 0.0f; xx += 8.0f)
			if (idAtT(xx, yy) == crossCard0) { cardX = xx + 2.0f; cardY = yy + 3.0f; }
	REQUIRE_MESSAGE(cardY > 0.0f, "the new detail level has no Cross Card button");
	clickT(cardX, cardY);
	CHECK(layer().lods[0].meshAssetId == HE::kEngineCrossCardMeshId);
	CHECK(undo.undoDepth() == depth + 1);
#ifdef HE_EDITOR_DEPS_DIR
	CHECK(cm.getStaticMesh(HE::kEngineCrossCardMeshId) != nullptr);
#endif

	if (const char* dir = std::getenv("HE_UI_DUMP_DIR"); dir && *dir)
	{
		he_ui::Image img;
		tallFrame(false, &img);
		if (img.valid()) he_ui::writeBmp(img, std::string(dir) + "/inspector-foliage-levels.bmp");
	}

	// Back: first the card, then the level itself.
	REQUIRE(undo.undo());
	REQUIRE(layer().lods.size() == 1u);
	CHECK(layer().lods[0].meshAssetId == HE::UUID{});
	REQUIRE(undo.undo());
	CHECK(layer().lods.empty());
}

TEST_CASE("inspector ui: the Sky's groups are framed bars, not rows, and fold open")
{
	// Sun & Moon, Clouds ... are groups inside the Environment component. They have to
	// read as groups: the bar is drawn (a frame, not a bare tree row) and its rows sit
	// under it. Looked at with HE_UI_DUMP_DIR; the assertion is that the panel runs.
	Harness harness;
	constexpr int TW = 420, TH = 900;
	ImGui::GetIO().DisplaySize = ImVec2(float(TW), float(TH));

	HorizonWorld world;
	EditorUndo   undo;
	undo.setWorld(&world);
	auto& reg = world.registry();
	const Entity sky = world.createEntity("Sky");
	reg.emplace<TransformComponent>(sky);
	reg.emplace<EnvironmentComponent>(sky);

	ContextBits bits;
	AppContext ctx = bits.make(world, undo);
	he_ui::Image img;
	for (int i = 0; i < 4; ++i)
	{
		ImGui::NewFrame();
		ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f));
		ImGui::SetNextWindowSize(ImVec2(float(TW) - 20.0f, float(TH) - 20.0f));
		ImGui::Begin("Details");
		InspectorPanel::renderFor(ctx, world, sky, &undo);
		ImGui::End();
		ImGui::Render();
		if (i == 3) img = he_ui::rasterize(ImGui::GetDrawData(), TW, TH);
	}
	REQUIRE(img.valid());
	if (const char* dir = std::getenv("HE_UI_DUMP_DIR"); dir && *dir)
		he_ui::writeBmp(img, std::string(dir) + "/inspector-sky.bmp");
}

TEST_CASE("inspector ui: the Sky's Seasons group draws the season and its four entries")
{
	// Seasons is folded by default; a click on its bar opens it so its rows are drawn (and
	// can be looked at with HE_UI_DUMP_DIR). Drawing must not change a value: Sun Height is
	// shown in degrees but stored as the arc's lean, and an entry nobody touched has to keep
	// its exact number, or the summer sky would drift by a rounding step.
	Harness harness;
	constexpr int TW = 420, TH = 1000;
	ImGui::GetIO().DisplaySize = ImVec2(float(TW), float(TH));

	HorizonWorld world;
	EditorUndo   undo;
	undo.setWorld(&world);
	auto& reg = world.registry();
	const Entity sky = world.createEntity("Sky");
	reg.emplace<TransformComponent>(sky);
	auto& env = reg.emplace<EnvironmentComponent>(sky);
	env.season = 2.5f;
	const EnvironmentComponent before = env;

	ContextBits bits;
	AppContext ctx = bits.make(world, undo);
	he_ui::Image img;
	ImGuiIO& io = ImGui::GetIO();
	for (int i = 0; i < 8; ++i)
	{
		// The Seasons bar sits under Day Length and its hint (y 259 in a 420 x 1000 frame).
		if (i == 2) io.AddMousePosEvent(120.0f, 259.0f);
		if (i == 3) io.AddMouseButtonEvent(0, true);
		if (i == 4) io.AddMouseButtonEvent(0, false);
		if (i == 5) io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
		ImGui::NewFrame();
		ImGui::SetNextWindowPos(ImVec2(10.0f, 10.0f));
		ImGui::SetNextWindowSize(ImVec2(float(TW) - 20.0f, float(TH) - 20.0f));
		ImGui::Begin("Details");
		InspectorPanel::renderFor(ctx, world, sky, &undo);
		ImGui::End();
		ImGui::Render();
		if (i == 7) img = he_ui::rasterize(ImGui::GetDrawData(), TW, TH);
	}
	REQUIRE(img.valid());
	CHECK(env.season == before.season);
	for (int i = 0; i < kSeasonCount; ++i)
	{
		CHECK(env.seasonSky[i].sunTilt == before.seasonSky[i].sunTilt);
		CHECK(env.seasonSky[i].daylight == before.seasonSky[i].daylight);
	}
	if (const char* dir = std::getenv("HE_UI_DUMP_DIR"); dir && *dir)
		he_ui::writeBmp(img, std::string(dir) + "/inspector-sky-seasons.bmp");
}
