#include "ViewportToolbar.h"

#ifdef HE_IMGUI_ENABLED

#include "EditorApplication.h"   // AppContext, EditorConfig, EditorMode
#include "EditorCamera.h"
#include "CameraBookmarks.h"     // the view popup's bookmark rows
#include "ViewportPanel.h"       // renderSizePx() for the options popup readout
#include "EditorToolbar.h"        // palette, metrics, cell/well — shared with the SC bar
#include "EditorWidgets.h"        // helpForKey — the bar's controls explain themselves
#include "EditorHelp.h"          // the options popup's scope

#include <HorizonScene/EngineApi.h>   // HE::impl::time — the GAME's clock, next to the editor's transport
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/Components/CameraComponent.h>      // Look Through: is the selection a camera
#include <HorizonScene/Components/TransformComponent.h>

#include <imgui.h>
#include <imgui_internal.h>      // dock node: the hidden-tab-bar "unhide" corner
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace ViewportToolbar
{
namespace
{

// ── Scene-only colour ────────────────────────────────────────────────────────
// The shared palette lives in EditorToolbar.h. What stays here is the one thing
// only this bar has: play mode, which tints the whole strip so "am I editing or
// playing?" is answered in peripheral vision rather than by reading a button.
using namespace EditorToolbar;

constexpr ImU32 kPlayFg   = kGood;
constexpr ImU32 kStopFg   = kBad;
constexpr ImU32 kPlayWell = kGoodWell;
constexpr ImU32 kStopWell = kBadWell;
constexpr ImU32 kPlayTint = IM_COL32(222, 92, 92, 16);   // whole-bar wash while running
// …and its frozen counterpart. A paused session is still a session — the bar has
// to stay washed, or a pause reads as "back in the editor" from across the room.
constexpr ImU32 kPauseTint = IM_COL32(230, 176, 86, 16); // kWarn, same weight

// ── Icons ────────────────────────────────────────────────────────────────────
// Drawn as vectors rather than shipped as textures: the bar has to look right at
// any UI font scale and on HiDPI, and a 16 px PNG does neither. `s` is the box
// the glyph is fitted into, `c` its centre.
constexpr float kPi = 3.14159265358979323846f;   // IM_PI is in imgui_internal.h

// Mouse pointer — View mode (click to select, drag the gizmo).
void iconCursor(ImDrawList* dl, const ImVec2& c, float s, ImU32 col)
{
	const float h = s * 0.5f;
	const ImVec2 p[7] = {
		{ c.x - h * 0.52f, c.y - h },
		{ c.x - h * 0.52f, c.y + h * 0.70f },
		{ c.x - h * 0.14f, c.y + h * 0.28f },
		{ c.x + h * 0.14f, c.y + h },
		{ c.x + h * 0.44f, c.y + h * 0.85f },
		{ c.x + h * 0.14f, c.y + h * 0.18f },
		{ c.x + h * 0.58f, c.y + h * 0.12f },
	};
	dl->AddPolyline(p, 7, col, ImDrawFlags_Closed, stroke(s));
}

// Two peaks — Landscape mode.
void iconTerrain(ImDrawList* dl, const ImVec2& c, float s, ImU32 col)
{
	const float h = s * 0.5f;
	dl->AddTriangleFilled({ c.x - h,          c.y + h * 0.72f },
	                      { c.x - h * 0.18f,  c.y - h * 0.30f },
	                      { c.x + h * 0.42f,  c.y + h * 0.72f }, col);
	dl->AddTriangleFilled({ c.x - h * 0.06f,  c.y + h * 0.72f },
	                      { c.x + h * 0.40f,  c.y - h * 0.78f },
	                      { c.x + h,          c.y + h * 0.72f }, col);
}

// A curve through three points — Spline mode.
void iconSpline(ImDrawList* dl, const ImVec2& c, float s, ImU32 col)
{
	const float h = s * 0.5f, t = stroke(s);
	const ImVec2 a(c.x - h * 0.92f, c.y + h * 0.55f);
	const ImVec2 b(c.x - h * 0.05f, c.y - h * 0.55f);
	const ImVec2 d(c.x + h * 0.92f, c.y + h * 0.20f);
	dl->AddBezierCubic(a, { a.x + h * 0.55f, a.y - h * 1.10f }, { b.x - h * 0.55f, b.y },
	                   b, col, t);
	dl->AddBezierCubic(b, { b.x + h * 0.55f, b.y }, { d.x - h * 0.50f, d.y - h * 1.00f },
	                   d, col, t);
	for (const ImVec2& p : { a, b, d })
		dl->AddCircleFilled(p, t * 1.35f, col);
}

// Four-way arrow — Move.
void iconMove(ImDrawList* dl, const ImVec2& c, float s, ImU32 col)
{
	const float h = s * 0.5f, t = stroke(s), a = s * 0.155f, b = a * 1.15f;
	dl->AddLine({ c.x - h + b, c.y }, { c.x + h - b, c.y }, col, t);
	dl->AddLine({ c.x, c.y - h + b }, { c.x, c.y + h - b }, col, t);
	dl->AddTriangleFilled({ c.x - h, c.y }, { c.x - h + b, c.y - a }, { c.x - h + b, c.y + a }, col);
	dl->AddTriangleFilled({ c.x + h, c.y }, { c.x + h - b, c.y - a }, { c.x + h - b, c.y + a }, col);
	dl->AddTriangleFilled({ c.x, c.y - h }, { c.x - a, c.y - h + b }, { c.x + a, c.y - h + b }, col);
	dl->AddTriangleFilled({ c.x, c.y + h }, { c.x - a, c.y + h - b }, { c.x + a, c.y + h - b }, col);
}

// Open circular arrow — Rotate.
void iconRotate(ImDrawList* dl, const ImVec2& c, float s, ImU32 col)
{
	const float r = s * 0.40f, t = stroke(s);
	const float aEnd = kPi * 1.72f;
	dl->PathArcTo(c, r, kPi * 0.28f, aEnd, 28);
	dl->PathStroke(col, 0, t);

	const ImVec2 e(c.x + std::cos(aEnd) * r, c.y + std::sin(aEnd) * r);
	const ImVec2 tangent(-std::sin(aEnd), std::cos(aEnd));   // direction of travel
	const ImVec2 radial(std::cos(aEnd), std::sin(aEnd));
	const float  k = s * 0.20f;
	dl->AddTriangleFilled({ e.x + tangent.x * k,          e.y + tangent.y * k },
	                      { e.x - radial.x * k * 0.72f,   e.y - radial.y * k * 0.72f },
	                      { e.x + radial.x * k * 0.72f,   e.y + radial.y * k * 0.72f }, col);
}

// Small box → big box on a diagonal — Scale.
void iconScale(ImDrawList* dl, const ImVec2& c, float s, ImU32 col)
{
	const float h = s * 0.5f, t = stroke(s);
	const ImVec2 lo(c.x - h * 0.62f, c.y + h * 0.62f);
	const ImVec2 hi(c.x + h * 0.58f, c.y - h * 0.58f);
	dl->AddLine(lo, hi, col, t);
	const float a = s * 0.13f, b = s * 0.21f;
	dl->AddRectFilled({ lo.x - a, lo.y - a }, { lo.x + a, lo.y + a }, col, 1.0f);
	dl->AddRect({ hi.x - b, hi.y - b }, { hi.x + b, hi.y + b }, col, 1.5f, 0, t);
}

// Isometric cube — Local axes.
void iconCube(ImDrawList* dl, const ImVec2& c, float s, ImU32 col)
{
	const float r = s * 0.47f, t = stroke(s);
	ImVec2 p[6];
	for (int i = 0; i < 6; ++i)
	{
		const float a = -kPi * 0.5f + i * (kPi / 3.0f);
		p[i] = ImVec2(c.x + std::cos(a) * r, c.y + std::sin(a) * r);
	}
	dl->AddPolyline(p, 6, col, ImDrawFlags_Closed, t);
	dl->AddLine(c, p[0], col, t);   // up
	dl->AddLine(c, p[2], col, t);   // lower right
	dl->AddLine(c, p[4], col, t);   // lower left
}

// Globe — World axes.
void iconGlobe(ImDrawList* dl, const ImVec2& c, float s, ImU32 col)
{
	const float r = s * 0.47f, t = stroke(s);
	dl->AddCircle(c, r, col, 24, t);
	dl->AddLine({ c.x - r, c.y }, { c.x + r, c.y }, col, t);
	ImVec2 e[24];
	for (int i = 0; i < 24; ++i)
	{
		const float a = i * (2.0f * kPi / 24.0f);
		e[i] = ImVec2(c.x + std::cos(a) * r * 0.45f, c.y + std::sin(a) * r);
	}
	dl->AddPolyline(e, 24, col, ImDrawFlags_Closed, t);
}

// 3×3 grid — snapping.
void iconGrid(ImDrawList* dl, const ImVec2& c, float s, ImU32 col)
{
	const float h = s * 0.45f, t = stroke(s), third = (h * 2.0f) / 3.0f;
	dl->AddRect({ c.x - h, c.y - h }, { c.x + h, c.y + h }, col, 1.5f, 0, t);
	for (int i = 1; i < 3; ++i)
	{
		const float o = -h + third * i;
		dl->AddLine({ c.x + o, c.y - h }, { c.x + o, c.y + h }, col, t * 0.8f);
		dl->AddLine({ c.x - h, c.y + o }, { c.x + h, c.y + o }, col, t * 0.8f);
	}
}

// Camera body + lens — editor fly speed.
void iconCamera(ImDrawList* dl, const ImVec2& c, float s, ImU32 col)
{
	const float h = s * 0.5f, t = stroke(s);
	dl->AddRect({ c.x - h, c.y - h * 0.62f }, { c.x + h * 0.72f, c.y + h * 0.68f }, col, 2.0f, 0, t);
	dl->AddCircle({ c.x - h * 0.16f, c.y + h * 0.03f }, h * 0.32f, col, 16, t);
	dl->AddLine({ c.x - h * 0.55f, c.y - h * 0.62f }, { c.x - h * 0.30f, c.y - h },  col, t);
	dl->AddLine({ c.x - h * 0.30f, c.y - h },         { c.x + h * 0.05f, c.y - h },  col, t);
	dl->AddLine({ c.x + h * 0.05f, c.y - h },         { c.x + h * 0.22f, c.y - h * 0.62f }, col, t);
}

// Eye — the view preset (Perspective / Top / Front / …).
void iconEye(ImDrawList* dl, const ImVec2& c, float s, ImU32 col)
{
	const float h = s * 0.5f, t = stroke(s);
	// Two arcs meeting at the corners of the eye, then the pupil.
	dl->PathArcTo({ c.x, c.y + h * 0.55f }, h * 1.15f, kPi * 1.22f, kPi * 1.78f, 14);
	dl->PathStroke(col, 0, t);
	dl->PathArcTo({ c.x, c.y - h * 0.55f }, h * 1.15f, kPi * 0.22f, kPi * 0.78f, 14);
	dl->PathStroke(col, 0, t);
	dl->AddCircleFilled(c, h * 0.30f, col, 12);
}

// Half-shaded sphere — the view mode (Lit / Unlit / Wireframe / G-buffer).
// A circle with its right half filled: the one glyph that says "shading"
// without being a light bulb (which would say "lights").
void iconShading(ImDrawList* dl, const ImVec2& c, float s, ImU32 col)
{
	const float h = s * 0.5f, t = stroke(s);
	dl->AddCircle(c, h * 0.92f, col, 20, t);
	dl->PathArcTo(c, h * 0.92f, -kPi * 0.5f, kPi * 0.5f, 14);
	dl->PathFillConvex(col);
}

// Three stacked layers — the Show flags (what is drawn over the scene). The
// eye was the obvious glyph and is already the View cell's.
void iconLayers(ImDrawList* dl, const ImVec2& c, float s, ImU32 col)
{
	const float h = s * 0.5f, t = stroke(s);
	// One flat diamond, seen from above; the two below are its outline shifted
	// down, clipped to the lower half so they read as stacked, not overlaid.
	auto diamond = [&](float dy, bool fill)
	{
		const ImVec2 p[4] = {
			{ c.x,           c.y + dy - h * 0.42f },
			{ c.x + h,       c.y + dy },
			{ c.x,           c.y + dy + h * 0.42f },
			{ c.x - h,       c.y + dy },
		};
		if (fill) dl->AddConvexPolyFilled(p, 4, col);
		else      dl->AddPolyline(p, 4, col, ImDrawFlags_Closed, t);
	};
	diamond(-h * 0.40f, true);
	// Lower halves of the two outlines below: a V under the top sheet.
	for (float dy : { 0.0f, h * 0.40f })
	{
		dl->AddLine({ c.x - h, c.y + dy }, { c.x, c.y + dy + h * 0.42f }, col, t);
		dl->AddLine({ c.x,     c.y + dy + h * 0.42f }, { c.x + h, c.y + dy }, col, t);
	}
}

// Two sliders — viewport options.
void iconSliders(ImDrawList* dl, const ImVec2& c, float s, ImU32 col)
{
	const float h = s * 0.5f, t = stroke(s), knob = s * 0.15f;
	const float y0 = c.y - h * 0.42f, y1 = c.y + h * 0.42f;
	dl->AddLine({ c.x - h, y0 }, { c.x + h, y0 }, col, t);
	dl->AddLine({ c.x - h, y1 }, { c.x + h, y1 }, col, t);
	dl->AddCircleFilled({ c.x - h * 0.30f, y0 }, knob, col, 12);
	dl->AddCircleFilled({ c.x + h * 0.34f, y1 }, knob, col, 12);
}

// Fallbacks for the transport, used when Play.tga / Stop.tga failed to load.
void iconPlay(ImDrawList* dl, const ImVec2& c, float s, ImU32 col)
{
	const float h = s * 0.5f;
	dl->AddTriangleFilled({ c.x - h * 0.72f, c.y - h },
	                      { c.x - h * 0.72f, c.y + h },
	                      { c.x + h * 0.86f, c.y }, col);
}

void iconStop(ImDrawList* dl, const ImVec2& c, float s, ImU32 col)
{
	const float h = s * 0.42f;
	dl->AddRectFilled({ c.x - h, c.y - h }, { c.x + h, c.y + h }, col, 1.5f);
}

// Play into a wall — one frame forward, then frozen again. Pause is the shared
// EditorToolbar glyph; this one has no home outside the transport.
void iconStep(ImDrawList* dl, const ImVec2& c, float s, ImU32 col)
{
	const float h = s * 0.44f, r = s * 0.44f, bar = s * 0.13f;
	dl->AddTriangleFilled({ c.x - r, c.y - h },
	                      { c.x - r, c.y + h },
	                      { c.x + r - bar * 2.2f, c.y }, col);
	dl->AddRectFilled({ c.x + r - bar, c.y - h }, { c.x + r, c.y + h }, col, 1.0f);
}

// Step Node: the play-into-a-wall glyph with a node in it — a small hollow
// box where the bar is, because the step stops at a NODE, not at a frame.
void iconStepNode(ImDrawList* dl, const ImVec2& c, float s, ImU32 col)
{
	const float h = s * 0.44f, r = s * 0.44f, box = s * 0.30f;
	dl->AddTriangleFilled({ c.x - r, c.y - h },
	                      { c.x - r, c.y + h },
	                      { c.x + r - box * 2.4f, c.y }, col);
	dl->AddRect({ c.x + r - box * 2.0f, c.y - box }, { c.x + r, c.y + box }, col, 1.0f, 0, 1.5f);
}

// Snap increment for the armed operation, formatted for the value cell.
void snapText(const State& st, ImGuizmo::OPERATION op, char* buf, size_t n)
{
	if (op == ImGuizmo::ROTATE)     std::snprintf(buf, n, "%g\xc2\xb0", st.snapRotate);
	else if (op == ImGuizmo::SCALE) std::snprintf(buf, n, "%g\xc3\x97", st.snapScale);
	// A move snapping to the scene has no increment to print; the cell says
	// what it snaps to instead.
	else if (st.snapMode == State::SnapMode::Surface) std::snprintf(buf, n, "Surf");
	else if (st.snapMode == State::SnapMode::Vertex)  std::snprintf(buf, n, "Vert");
	else                            std::snprintf(buf, n, "%g m",       st.snapTranslate);
}

// The three things a move can snap to, as rows. Shared by the snap cell's
// popup and the options popup so the two never disagree on the wording.
void snapModeRows(State& st)
{
	struct Mode { State::SnapMode mode; const char* label; };
	static const Mode kModes[] = {
		{ State::SnapMode::Grid,    "Snap to grid" },
		{ State::SnapMode::Surface, "Snap to surface" },
		{ State::SnapMode::Vertex,  "Snap to vertex" },
	};
	for (const Mode& mo : kModes)
		if (EditorWidgets::menuItem(mo.label, nullptr, st.snapMode == mo.mode))
		{
			st.snapMode    = mo.mode;
			st.snapEnabled = true;
		}
}

// ── What the GAME's clock is doing ───────────────────────────────────────────
// Distinct from the band wash, which reports the EDITOR's pause — the button in
// this bar. This reports the other clock: the one the running scene sets with
// Set Time Scale, Pause Game and Hit Stop. Without it those three are invisible
// from the editor, and "the preview is frozen" has two possible causes with no
// way to tell them apart.
//
// Highest-priority state wins: a hit stop and a pause both hold the clock at
// zero, and reporting the scale underneath them would say "1×" about a scene
// that is not moving.
struct ClockState
{
	char  text[16] = "1\xc3\x97";
	ImU32 fg       = kFgDim;   // dim = nothing to see; amber = the clock is not normal
};

ClockState gameClockState(bool playing)
{
	ClockState s;
	// Outside play mode the clock is not running at all, so whatever it last
	// held says nothing about anything. Show the resting state, dimmed.
	if (!playing) return s;

	if (HE::impl::time::isFrozen())
	{
		std::snprintf(s.text, sizeof(s.text), "Freeze");
		s.fg = kWarn;
	}
	else if (HE::impl::time::isPaused())
	{
		std::snprintf(s.text, sizeof(s.text), "Paused");
		s.fg = kWarn;
	}
	else
	{
		const float scale = HE::impl::time::timeScale();
		std::snprintf(s.text, sizeof(s.text), "%g\xc3\x97", scale);
		// Not an exact compare against 1: the scale is a float somebody typed or
		// a script computed, and 0.9999 is not worth shouting about.
		if (std::fabs(scale - 1.0f) > 1e-3f) { s.fg = kWarn; }
	}
	return s;
}

// The snap presets a viewport actually wants, per operation.
void snapPresets(State& st, ImGuizmo::OPERATION op)
{
	struct Preset { const char* label; float value; };
	static const Preset kMove[]   = { {"0.1 m",1e-1f}, {"0.25 m",0.25f}, {"0.5 m",0.5f},
	                                  {"1 m",1.0f},    {"5 m",5.0f},     {"10 m",10.0f} };
	static const Preset kRotate[] = { {"1\xc2\xb0",1.0f},  {"5\xc2\xb0",5.0f},  {"10\xc2\xb0",10.0f},
	                                  {"15\xc2\xb0",15.0f},{"45\xc2\xb0",45.0f},{"90\xc2\xb0",90.0f} };
	static const Preset kScale[]  = { {"0.05\xc3\x97",0.05f}, {"0.1\xc3\x97",0.1f}, {"0.25\xc3\x97",0.25f},
	                                  {"0.5\xc3\x97",0.5f},   {"1\xc3\x97",1.0f} };

	const Preset* list  = kMove;
	int           count = IM_ARRAYSIZE(kMove);
	float*        value = &st.snapTranslate;
	const char*   title = "Move snap";
	float         step  = 0.1f;
	if (op == ImGuizmo::ROTATE)
	{
		list = kRotate; count = IM_ARRAYSIZE(kRotate); value = &st.snapRotate;
		title = "Rotate snap"; step = 1.0f;
	}
	else if (op == ImGuizmo::SCALE)
	{
		list = kScale; count = IM_ARRAYSIZE(kScale); value = &st.snapScale;
		title = "Scale snap"; step = 0.05f;
	}

	ImGui::TextDisabled("%s", title);
	ImGui::Separator();
	for (int i = 0; i < count; ++i)
		if (ImGui::Selectable(list[i].label, *value == list[i].value))
		{
			*value = list[i].value;
			st.snapEnabled = true;
		}
	ImGui::Separator();
	ImGui::SetNextItemWidth(110.0f);
	if (ImGui::InputFloat("##custom", value, step, step * 4.0f, "%g"))
		*value = std::max(1e-4f, *value);
}

// Everything the bar can hide when it runs out of room, plus the settings that
// were never worth a permanent cell.
void optionsPopup(AppContext& ctx, State& st)
{
	// Everything in here is looked up as "Viewport Options/<its label>" — the
	// popup is where the bar hides what it cannot fit, so it is also where a
	// reader is least likely to know what they are looking at.
	HE::Ed::Help::Scope helpScope("Viewport Options");
	ImGui::TextDisabled("Snapping");
	ImGui::Separator();
	EditorWidgets::checkbox("Snapping", &st.snapEnabled);
	// What a MOVE snaps to; rotate and scale always use their increments.
	snapModeRows(st);
	ImGui::SetNextItemWidth(90.0f);
	ImGui::InputFloat("Move (m)",    &st.snapTranslate, 0.1f, 1.0f, "%g");
	ImGui::SetNextItemWidth(90.0f);
	ImGui::InputFloat("Rotate (\xc2\xb0)", &st.snapRotate, 1.0f, 15.0f, "%g");
	ImGui::SetNextItemWidth(90.0f);
	ImGui::InputFloat("Scale (\xc3\x97)",  &st.snapScale, 0.05f, 0.25f, "%g");
	st.snapTranslate = std::max(1e-4f, st.snapTranslate);
	st.snapRotate    = std::max(1e-4f, st.snapRotate);
	st.snapScale     = std::max(1e-4f, st.snapScale);
	EditorWidgets::checkbox("Rest on surface", &st.snapSurfaceRest);
	ImGui::SetNextItemWidth(90.0f);
	ImGui::InputFloat("Vertex radius (px)", &st.snapVertexRadiusPx, 4.0f, 8.0f, "%g");
	st.snapVertexRadiusPx = std::clamp(st.snapVertexRadiusPx, 4.0f, 200.0f);

	ImGui::Spacing();
	ImGui::TextDisabled("Gizmo");
	ImGui::Separator();
	EditorWidgets::checkbox("Screen-space rotation ring", &st.rotateScreenRing);
	if (ImGui::IsItemHovered())
		ImGui::SetTooltip("The rotate gizmo's outer ring, which rotates about the view axis");

	ImGui::Spacing();
	ImGui::TextDisabled("Camera");
	ImGui::Separator();
	ImGui::SetNextItemWidth(160.0f);
	if (ImGui::SliderFloat("Speed##vpCam", &ctx.editorConfig.EditorCameraSpeed,
	                       1.0f, 50.0f, "%.1f u/s") && ctx.editorCamera)
		ctx.editorCamera->setFlySpeed(ctx.editorConfig.EditorCameraSpeed);

	ImGui::Spacing();
	ImGui::TextDisabled("Viewport");
	ImGui::Separator();
	int pxW = 0, pxH = 0;
	ViewportPanel::renderSizePx(pxW, pxH);
	ImGui::Text("Render target: %d \xc3\x97 %d px", pxW, pxH);
}

// The Show flags: one checkbox per overlay the editor draws over the scene.
// Edited in place on ViewportPanel's state rather than cached in State: the
// flags belong to the code that draws the overlays, and the config restores
// them there at startup without this bar being told. "All" / "None" at the
// bottom because the common case is "just the scene for a moment" and eight
// clicks is not a moment.
void showPopup(AppContext&)
{
	HE::Ed::Help::Scope helpScope("Viewport Show");
	ViewportPanel::ShowFlags& f = ViewportPanel::showFlags();
	ImGui::TextDisabled("Scene");
	ImGui::Separator();
	EditorWidgets::checkbox("Ground Grid",    &f.groundGrid);
	EditorWidgets::checkbox("Editor Icons",   &f.editorIcons);
	EditorWidgets::checkbox("Selection",      &f.selection);
	ImGui::Spacing();
	ImGui::TextDisabled("Physics & AI");
	ImGui::Separator();
	EditorWidgets::checkbox("Colliders",      &f.colliders);
	EditorWidgets::checkbox("Joints",         &f.joints);
	EditorWidgets::checkbox("NavMesh",        &f.navMesh);
	ImGui::Spacing();
	ImGui::TextDisabled("Authoring");
	ImGui::Separator();
	EditorWidgets::checkbox("Guides",         &f.guides);
	EditorWidgets::checkbox("Script Debug",   &f.scriptDebug);
	EditorWidgets::checkbox("Collaborators",  &f.collaborators);
	ImGui::Spacing();
	ImGui::TextDisabled("Diagnostics");
	ImGui::Separator();
	EditorWidgets::checkbox("Stats",          &f.stats);
	ImGui::Separator();
	// "All" is the DEFAULTS, not "every switch on": the stats readout is off by
	// default on purpose (a diagnostic, not part of looking at the scene), and
	// asking for all the overlays back must not also switch that on.
	if (EditorWidgets::menuItem("Show All Overlays"))  f = ViewportPanel::ShowFlags{};
	if (EditorWidgets::menuItem("Hide All Overlays"))
	{
		int n = 0;
		const ViewportPanel::ShowFlagField* fields = ViewportPanel::showFlagFields(n);
		for (int i = 0; i < n; ++i) f.*(fields[i].member) = false;
	}
}

} // namespace

// The view picker: one axis view per row, then the projection on its own.
// Picking an axis view goes orthographic with it (that is what a Top view is
// for); "Perspective" only puts the lens back and keeps the heading, which is
// also how you get a perspective look from straight above if you want one.
//
// Takes the CAMERA rather than the context, because the secondary viewports
// open the same picker over their own cameras — and a second copy of the rows
// is how the two would come to disagree about what "Right" means.
void viewPopup(EditorCamera& cam)
{
	HE::Ed::Help::Scope helpScope("Viewport View");
	using VP = EditorCamera::ViewPreset;
	const VP current = cam.currentPreset();
	struct Row { VP preset; const char* label; const char* shortcut; };
	const Row rows[] = {
		{ VP::Perspective, "Perspective", "Num 5" },
		{ VP::Top,         "Top",         "Num 7" },
		{ VP::Bottom,      "Bottom",      "Ctrl+Num 7" },
		{ VP::Front,       "Front",       "Num 1" },
		{ VP::Back,        "Back",        "Ctrl+Num 1" },
		{ VP::Right,       "Right",       "Num 3" },
		{ VP::Left,        "Left",        "Ctrl+Num 3" },
	};
	for (const Row& r : rows)
	{
		const bool on = (r.preset == current) && (r.preset != VP::Perspective || !cam.orthographic());
		if (EditorWidgets::menuItem(r.label, r.shortcut, on))
			cam.applyPreset(r.preset);
		if (r.preset == VP::Perspective) ImGui::Separator();
	}
	ImGui::Separator();
	bool ortho = cam.orthographic();
	if (EditorWidgets::checkbox("Orthographic", &ortho))
		cam.setOrthographic(ortho);

	// Bookmarks: the digit keys as rows, for the hand that is on the mouse.
	// Jumping is the frequent verb and sits at the top level of the submenu;
	// setting and clearing are one level further in, so a slip cannot
	// overwrite a view it took a minute to find.
	ImGui::Separator();
	CameraBookmarks::Set& marks = CameraBookmarks::editorSet();
	if (ImGui::BeginMenu("Bookmarks"))
	{
		char label[32], shortcut[16];
		for (int i = 0; i < CameraBookmarks::kSlots; ++i)
		{
			std::snprintf(label, sizeof(label), "Bookmark %d", i);
			std::snprintf(shortcut, sizeof(shortcut), "%d", i);
			if (ImGui::MenuItem(label, shortcut, false, marks.isSet(i)))
				marks.recall(i, cam);
			EditorWidgets::helpForKey("viewport.bookmark-go");
		}
		ImGui::Separator();
		if (ImGui::BeginMenu("Set Bookmark"))
		{
			for (int i = 0; i < CameraBookmarks::kSlots; ++i)
			{
				std::snprintf(label, sizeof(label), "Set Bookmark %d", i);
				std::snprintf(shortcut, sizeof(shortcut), "Ctrl+%d", i);
				if (ImGui::MenuItem(label, shortcut, marks.isSet(i)))
					marks.store(i, cam);
				EditorWidgets::helpForKey("viewport.bookmark-set");
			}
			ImGui::EndMenu();
		}
		EditorWidgets::helpForLabel("Set Bookmark");
		if (EditorWidgets::menuItem("Clear Bookmarks", nullptr, false, marks.any()))
			marks.clearAll();
		ImGui::EndMenu();
	}
	EditorWidgets::helpForLabel("Bookmarks");
}

void lookThroughRows(AppContext& ctx, State& st)
{
	HE::Ed::Help::Scope helpScope("Viewport View");
	ImGui::Separator();
	if (st.lookThrough != HE::UUID{})
	{
		if (EditorWidgets::menuItem("Stop Looking Through Camera", nullptr, true))
			st.lookThrough = HE::UUID{};
		return;
	}
	// Offered for the selected entity when it IS a camera; greyed out otherwise,
	// and the help sentence says what to select.
	const entt::entity sel = ctx.selection.primary();
	const bool canLook = ctx.world && !ctx.isPlaying && sel != entt::null &&
	                     ctx.world->registry().valid(sel) &&
	                     ctx.world->registry().all_of<CameraComponent, TransformComponent>(sel);
	if (EditorWidgets::menuItem("Look Through Selected Camera", nullptr, false, canLook))
		st.lookThrough = ctx.world->entityId(sel);   // zero without an id: nothing to lock to
}

namespace
{

// The view-mode picker: the three ways of drawing the whole scene, then the
// G-buffer attachments. The latter exist only on the deferred path — the rows
// stay visible but disabled on a forward frame (and on a backend without the
// path at all), and their help sentence says why, rather than vanishing and
// leaving the user to wonder where the option went. `deferred` = the renderer
// actually resolves through a G-buffer this frame (its GetRenderPath after the
// capability gate), not the preference alone.
void viewModePopup(AppContext& ctx, HE::ViewMode& viewMode)
{
	HE::Ed::Help::Scope helpScope("Viewport View Mode");
	using VM = HE::ViewMode;
	const bool deferred = ctx.renderer
	                   && ctx.renderer->GetCapabilities().supportsDeferredRendering
	                   && ctx.renderer->GetRenderPath() == HE::RenderPath::Deferred;
	struct Row { VM mode; const char* shortcut; };
	const Row rows[] = {
		{ VM::Lit,                   "Alt+4" },
		{ VM::Unlit,                 "Alt+3" },
		{ VM::Wireframe,             "Alt+2" },
		{ VM::GBufferBaseColor,      nullptr },
		{ VM::GBufferNormal,         nullptr },
		{ VM::GBufferRoughSpecMetal, nullptr },
		{ VM::GBufferEmissive,       nullptr },
		{ VM::RvtDebug,              nullptr },
		{ VM::Clusters,              nullptr },
		{ VM::ClusterLod,            nullptr },
	};
	for (const Row& r : rows)
	{
		if (r.mode == VM::RvtDebug) ImGui::Separator();
		if (r.mode == VM::GBufferBaseColor)
		{
			ImGui::Separator();
			ImGui::TextDisabled("G-Buffer");
		}
		const bool gb = HE::viewModeIsGBuffer(r.mode);
		if (EditorWidgets::menuItem(HE::viewModeName(r.mode), r.shortcut,
		                            viewMode == r.mode, !gb || deferred))
			viewMode = r.mode;
	}
}

} // namespace

void showRows(AppContext& ctx)                        { showPopup(ctx); }
void viewModeRows(AppContext& ctx, HE::ViewMode& mode) { viewModePopup(ctx, mode); }

void render(AppContext& ctx, State& st)
{
	ImDrawList*  dl     = ImGui::GetWindowDrawList();
	const ImVec2 origin = ImGui::GetCursorScreenPos();
	const float  barW   = ImGui::GetContentRegionAvail().x;
	const Metrics m     = metrics(origin.y);
	const bool   playing = ctx.isPlaying;
	const bool   paused  = playing && ctx.isPaused;

	// ── The strip itself ────────────────────────────────────────────────────
	// Its own darker band plus a hairline, so it reads as chrome rather than as
	// controls floating on the panel background. While the scene is running the
	// band is washed red and the hairline turns red with it — the "am I editing
	// or playing?" answer belongs in peripheral vision, not in a button icon.
	// A paused session washes amber instead: still running, but frozen.
	EditorToolbar::bar(origin, barW, m,
	                   playing ? (paused ? kPauseTint : kPlayTint) : 0u,
	                   playing ? (paused ? kWarn : kStopFg) : kBarLine,
	                   playing ? 2.0f : 1.0f);

	// The Scene panel starts with its dock tab bar hidden, and ImGui's way back —
	// a small triangle in the node's corner — is drawn during Begin(), i.e. UNDER
	// the band above. Re-draw it on top and keep the first group clear of it;
	// otherwise the only route back to the tab bar is an invisible 8 px corner.
	// Interaction is ImGui's ("#UNHIDE" already ran in Begin), this is paint only.
	float edgeL = kEdgeGap;
	{
		ImGuiWindow*   win  = ImGui::GetCurrentWindow();
		ImGuiDockNode* node = win ? win->DockNode : nullptr;
		if (win && win->DockIsActive && node && node->IsHiddenTabBar() && !node->IsNoTabBar())
		{
			const float  sz  = std::floor(ImGui::GetFontSize() * 0.70f);
			const float  hit = std::floor(ImGui::GetFontSize() * 0.55f);
			const ImVec2 p   = node->Pos;
			const bool   hov = ImGui::IsMouseHoveringRect(p, ImVec2(p.x + hit, p.y + hit), false);
			dl->AddTriangleFilled(p, ImVec2(p.x + sz, p.y), ImVec2(p.x, p.y + sz),
				ImGui::GetColorU32(hov ? ImGuiCol_ButtonHovered : ImGuiCol_Button));
			edgeL = std::max(kEdgeGap, sz + 3.0f);
		}
	}

	// ── Fit ─────────────────────────────────────────────────────────────────
	// Measure first, draw second: the transport has to be centred on the strip,
	// not on "whatever is left after the left-hand controls", and the shrink
	// steps below need the totals anyway. The orientation cell is measured with
	// the wider of its two labels so toggling it never reflows the row.
	const char* orientLabel = (st.mode == ImGuizmo::WORLD) ? "World" : "Local";
	const float orientW     = std::max(cellWidth(m, "World"), cellWidth(m, "Local"));
	const float snapValW    = std::floor(ImGui::CalcTextSize("88.88\xc2\xb0").x + kCellPadX * 2.0f);
	const float camValW     = std::floor(ImGui::CalcTextSize("88.8 u/s").x + kCellPadX * 2.0f);
	const float playW       = std::floor(m.cell * 2.0f);
	// The game-clock readout is measured at its WIDEST wording, not at the one
	// currently showing: a cell that grew when the scene entered slow motion
	// would shift Play sideways at exactly the moment somebody is reaching for
	// it. Same reason the orientation cell is measured with the longer label.
	const float clockW      = std::floor(std::max({ ImGui::CalcTextSize("0.25\xc3\x97").x,
	                                                ImGui::CalcTextSize("Paused").x,
	                                                ImGui::CalcTextSize("Freeze").x })
	                                     + kCellPadX * 2.0f);
	// Play/Stop, Pause, Step, Step Node and the clock readout in one well. All
	// four of the trailing cells are measured in even while the scene is
	// stopped — they dim rather than vanish, so the button the eye looks for
	// first does not move on the press that happens most.
	const float centreW     = kWellPad * 2.0f + playW + (kSegGap + m.cell) * 3.0f
	                                          + kSegGap + clockW;

	auto leftWidth = [&](bool labels, bool snap)
	{
		float w = kWellPad * 2.0f + cellWidth(m, labels ? "View" : nullptr) + kSegGap
		                          + cellWidth(m, labels ? "Landscape" : nullptr) + kSegGap
		                          + cellWidth(m, labels ? "Spline" : nullptr);
		w += kGroupGap + kWellPad * 2.0f + m.cell * 3.0f + kSegGap * 2.0f;
		w += kGroupGap + kWellPad * 2.0f + (labels ? orientW : m.cell);
		if (snap) w += kGroupGap + kWellPad * 2.0f + m.cell + kSegGap + snapValW;
		return w;
	};
	// The view cell is measured with its widest wording so switching from Top
	// to Perspective never reflows the row; icon-only once labels are gone.
	const float viewW       = std::max({ cellWidth(m, "Perspective"), cellWidth(m, "Bottom"),
	                                     cellWidth(m, "Ortho") });
	// Same rule for the view mode: measured at its widest label. The G-buffer
	// rows are shortened on the cell ("Normals" rather than the popup's full
	// wording is already short; "Rough / Spec / Metal" is not, so the cell
	// shows "G-Buffer" for any of those).
	const float modeW       = std::max({ cellWidth(m, "Wireframe"), cellWidth(m, "G-Buffer"),
	                                     cellWidth(m, "Unlit") });
	auto rightWidth = [&](bool camera, bool viewLabel)
	{
		float w = kWellPad * 2.0f + m.cell;                       // options button
		w += kWellPad * 2.0f + m.cell + kGroupGap;                // show flags (icon only)
		w += kWellPad * 2.0f + (viewLabel ? viewW : m.cell) + kGroupGap;   // view preset
		w += kWellPad * 2.0f + (viewLabel ? modeW : m.cell) + kGroupGap;   // view mode
		if (camera) w += kWellPad * 2.0f + m.cell + kSegGap + camValW + kGroupGap;
		return w;
	};

	const float slack   = edgeL + kEdgeGap + kGroupGap * 2.0f;     // breathing room around the transport
	bool labels = true, showCamera = true, showSnap = true;
	auto fits = [&] { return leftWidth(labels, showSnap) + centreW + rightWidth(showCamera, labels) + slack <= barW; };
	if (!fits()) labels     = false;
	if (!fits()) showCamera = false;
	if (!fits()) showSnap   = false;

	const float wLeft  = leftWidth(labels, showSnap);
	const float wRight = rightWidth(showCamera, labels);

	// ── Left zone: what the mouse does in the viewport ───────────────────────
	float x = origin.x + edgeL;

	// Editor mode. Three entries today, but the row is the natural home for any
	// future one (paint, foliage), so it stays a segmented list rather than a
	// checkbox pretending to be a mode.
	{
		const float wView = cellWidth(m, labels ? "View" : nullptr);
		const float wLand = cellWidth(m, labels ? "Landscape" : nullptr);
		const float wSpl  = cellWidth(m, labels ? "Spline" : nullptr);
		well(m, x, kWellPad * 2.0f + wView + kSegGap + wLand + kSegGap + wSpl);
		float cx = x + kWellPad;
		if (cell(m, cx, wView, "##vpModeView", iconCursor, labels ? "View" : nullptr,
		         ctx.editorConfig.mode == EditorMode::View, true,
		         "View mode — select and transform entities", "viewport.mode"))
			ctx.editorConfig.mode = EditorMode::View;
		cx += wView + kSegGap;
		if (cell(m, cx, wLand, "##vpModeLand", iconTerrain, labels ? "Landscape" : nullptr,
		         ctx.editorConfig.mode == EditorMode::Landscape, true,
		         "Landscape mode — sculpt and paint terrain", "viewport.mode"))
			ctx.editorConfig.mode = EditorMode::Landscape;
		cx += wLand + kSegGap;
		if (cell(m, cx, wSpl, "##vpModeSpline", iconSpline, labels ? "Spline" : nullptr,
		         ctx.editorConfig.mode == EditorMode::Spline, true,
		         "Spline mode — draw lines and outlines with points you can move", "viewport.mode"))
			ctx.editorConfig.mode = EditorMode::Spline;
		x += kWellPad * 2.0f + wView + kSegGap + wLand + kSegGap + wSpl + kGroupGap;
	}

	// Manipulation tools. Dead in Landscape mode (the gizmo is suppressed there
	// so a stray drag can't move the terrain out from under the brush), so they
	// dim instead of vanishing — the row keeps its shape either way. Spline mode
	// has a gizmo of its own on the selected point, Move only and always on the
	// world axes: Move / Rotate / Scale and the axes cell dim there too, and
	// the snapping beside them stays live because it applies to that gizmo.
	const bool gizmoUsable = ctx.editorConfig.mode == EditorMode::View;
	const bool snapUsable  = ctx.editorConfig.mode != EditorMode::Landscape;
	// The one gizmo a spline point has is Move, so the snap beside it speaks
	// metres whatever Rotate or Scale was armed in View mode.
	if (ctx.editorConfig.mode == EditorMode::Spline) st.op = ImGuizmo::TRANSLATE;
	{
		well(m, x, kWellPad * 2.0f + m.cell * 3.0f + kSegGap * 2.0f);
		float cx = x + kWellPad;
		struct Tool { const char* id; IconFn icon; ImGuizmo::OPERATION op;
		              const char* tip; const char* help; };
		const Tool tools[3] = {
			{ "##vpMove",   iconMove,   ImGuizmo::TRANSLATE, "Move (W)",   "viewport.translate" },
			{ "##vpRotate", iconRotate, ImGuizmo::ROTATE,    "Rotate (E)", "viewport.rotate"    },
			{ "##vpScale",  iconScale,  ImGuizmo::SCALE,     "Scale (R)",  "viewport.scale"     },
		};
		for (const Tool& t : tools)
		{
			if (cell(m, cx, m.cell, t.id, t.icon, nullptr, st.op == t.op, gizmoUsable,
			         t.tip, t.help))
				st.op = t.op;
			cx += m.cell + kSegGap;
		}
		x += kWellPad * 2.0f + m.cell * 3.0f + kSegGap * 2.0f + kGroupGap;
	}

	// Gizmo orientation. A two-state combo is one click too many for something
	// toggled this often; the cell shows the state it is IN and flips on click.
	{
		const float w = labels ? orientW : m.cell;
		well(m, x, kWellPad * 2.0f + w);
		if (cell(m, x + kWellPad, w, "##vpOrient",
		         (st.mode == ImGuizmo::WORLD) ? iconGlobe : iconCube,
		         labels ? orientLabel : nullptr, false, gizmoUsable,
		         st.mode == ImGuizmo::WORLD
		             ? "World axes — click for Local (object) axes"
		             : "Local axes — click for World (axis-aligned) axes",
		         "viewport.space"))
			st.mode = (st.mode == ImGuizmo::WORLD) ? ImGuizmo::LOCAL : ImGuizmo::WORLD;
		x += kWellPad * 2.0f + w + kGroupGap;
	}

	// Snapping: toggle + increment. The increment follows the armed tool, since
	// metres, degrees and factors are three different numbers.
	if (showSnap)
	{
		well(m, x, kWellPad * 2.0f + m.cell + kSegGap + snapValW);
		if (cell(m, x + kWellPad, m.cell, "##vpSnap", iconGrid, nullptr,
		         st.snapEnabled, snapUsable, "Snap while dragging the gizmo",
		         "viewport.snap"))
			st.snapEnabled = !st.snapEnabled;

		char buf[32];
		snapText(st, st.op, buf, sizeof(buf));
		const float vx = x + kWellPad + m.cell + kSegGap;
		ImGui::SetCursorScreenPos(ImVec2(vx, m.y + kWellPad));
		if (!snapUsable) ImGui::BeginDisabled();
		const bool pressed = ImGui::InvisibleButton("##vpSnapValue", ImVec2(snapValW, m.cell));
		const bool hovered = ImGui::IsItemHovered();
		if (snapUsable) ImGui::SetItemTooltip("Snap increment for the active tool");
		if (!snapUsable) ImGui::EndDisabled();
		if (hovered)
			dl->AddRectFilled(ImVec2(vx, m.y + kWellPad),
			                  ImVec2(vx + snapValW, m.y + kWellPad + m.cell), kHoverBg, kCellRound);
		const ImU32 fg = !snapUsable ? kFgDim : (st.snapEnabled ? kFgOn : kFg);
		const float tw = ImGui::CalcTextSize(buf).x;
		dl->AddText(ImVec2(std::floor(vx + (snapValW - tw) * 0.5f),
		                   std::floor(m.cy - ImGui::GetFontSize() * 0.5f)), fg, buf);
		if (pressed && snapUsable) ImGui::OpenPopup("##vpSnapPopup");
		if (ImGui::BeginPopup("##vpSnapPopup"))
		{
			// The mode rows share the options popup's help scope — same
			// labels, same explanations, whichever popup they were read in.
			HE::Ed::Help::Scope helpScope("Viewport Options");
			if (st.op == ImGuizmo::TRANSLATE)
			{
				snapModeRows(st);
				ImGui::Separator();
			}
			snapPresets(st, st.op);
			ImGui::EndPopup();
		}
		x += kWellPad * 2.0f + m.cell + kSegGap + snapValW + kGroupGap;
	}

	// ── Centre zone: what the editor is doing ───────────────────────────────
	// Centred on the strip, then clamped so it can never land under a group —
	// the old hand-tuned offset only looked centred at one panel width.
	{
		const float leftEnd    = origin.x + edgeL + wLeft;
		const float rightStart = origin.x + barW - kEdgeGap - wRight;
		float cx = origin.x + (barW - centreW) * 0.5f;
		cx = std::min(cx, rightStart - kGroupGap - centreW);
		cx = std::max(cx, leftEnd + kGroupGap);

		well(m, cx, centreW, playing ? kStopWell : kPlayWell);

		const ImVec2 p0(cx + kWellPad, m.y + kWellPad);
		ImGui::SetCursorScreenPos(p0);
		const bool pressed = ImGui::InvisibleButton("##vpPlay", ImVec2(playW, m.cell));
		const bool hovered = ImGui::IsItemHovered();
		const bool held    = ImGui::IsItemActive();
		// The one control in the bar that is not a cell(), so it asks for its
		// help itself. Worth the entry more than any other: what play mode
		// DISCARDS when it stops is the thing nobody is told until it bites.
		// An application project has no play mode — this same button restarts its
		// live preview instead, which is the only transport that means anything
		// there. Same place, same affordance, different verb.
		EditorWidgets::helpForKey(ctx.appLivePreview ? "viewport.restartPreview"
		                                            : "viewport.play");
		if (hovered || held)
			dl->AddRectFilled(p0, ImVec2(p0.x + playW, p0.y + m.cell),
			                  held ? kDownBg : kHoverBg, kCellRound);

		const ImU32   fg   = playing ? kStopFg : kPlayFg;
		const ImTextureID tex = playing ? ctx.toolbarIcons.stop : ctx.toolbarIcons.play;
		const ImVec2  c(std::floor(p0.x + playW * 0.5f), std::floor(m.cy));
		const float   g = std::floor(m.cell * 0.62f);
		if (tex)
			dl->AddImage(tex, ImVec2(c.x - g * 0.5f, c.y - g * 0.5f),
			                  ImVec2(c.x + g * 0.5f, c.y + g * 0.5f),
			             ImVec2(0, 0), ImVec2(1, 1), fg);
		else if (playing) iconStop(dl, c, g, fg);
		else              iconPlay(dl, c, g, fg);

		if (pressed)
		{
			if (ctx.appLivePreview) { if (ctx.restartAppPreview) ctx.restartAppPreview(); }
			else if (ctx.setPlayMode)                            ctx.setPlayMode(!playing);
		}

		// Pause freezes the world tick — physics, scripts, animation, particles —
		// while the viewport keeps drawing, which is what makes a frozen frame
		// worth looking at. It does NOT touch the game's time scale: that knob
		// belongs to the game's own pause menu, and two owners of one variable
		// fight each other.
		//
		// With a HorizonCode run stopped at a breakpoint the same cell is
		// Continue: the stopped run goes on, then the world. That is also why
		// it is enabled outside play mode when something is stopped — an
		// application project's UI runs without a session, and its stopped
		// run needs a way on.
		const bool  hcStopped = ctx.hcSuspended;
		float tx = p0.x + playW + kSegGap;
		if (cell(m, tx, m.cell, "##vpPause", EditorToolbar::iconPause, nullptr,
		         paused || hcStopped, playing || hcStopped,
		         hcStopped ? "Continue — run the stopped script on, then let the world tick"
		         : paused  ? "Resume — let the world tick again"
		                   : "Pause — freeze the world, keep drawing it",
		         hcStopped ? "viewport.continue" : "viewport.pause") &&
		    ctx.setPaused)
			ctx.setPaused(!(paused || hcStopped));

		tx += m.cell + kSegGap;
		if (cell(m, tx, m.cell, "##vpStep", iconStep, nullptr, false, playing,
		         "Step — advance one frame, then pause", "viewport.step") &&
		    ctx.stepFrame)
			ctx.stepFrame();

		// Step Node: only means something while a script is stopped.
		tx += m.cell + kSegGap;
		if (cell(m, tx, m.cell, "##vpStepNode", iconStepNode, nullptr, false, hcStopped,
		         "Step Node — run the stopped node, stop at the next", "viewport.step-node") &&
		    ctx.stepNode)
			ctx.stepNode();

		// The game's own clock, read only. It sits in the transport well because
		// that is where somebody looks when the preview stops moving — and the
		// answer is often that nothing in the editor stopped it.
		//
		// A hit box but no hover fill: the fill would promise a click that never
		// comes, while the box is what carries the tooltip and F1, and "why is
		// this frozen" is a question worth a paragraph.
		tx += m.cell + kSegGap;
		{
			const ClockState clock = gameClockState(playing);
			ImGui::SetCursorScreenPos(ImVec2(tx, m.y + kWellPad));
			ImGui::InvisibleButton("##vpClock", ImVec2(clockW, m.cell));
			EditorWidgets::helpForKey("viewport.time-scale");
			const ImU32 fg = playing ? clock.fg : kFgDim;
			const float tw = ImGui::CalcTextSize(clock.text).x;
			dl->AddText(ImVec2(std::floor(tx + (clockW - tw) * 0.5f),
			                   std::floor(m.cy - ImGui::GetFontSize() * 0.5f)),
			            fg, clock.text);
		}
	}

	// ── Right zone: how the viewport looks ──────────────────────────────────
	{
		float rx = origin.x + barW - kEdgeGap - wRight;

		// Fly speed. It lives in Preferences, which is the wrong distance away
		// from a camera that is too fast for the room you are standing in.
		if (showCamera)
		{
			const float w = kWellPad * 2.0f + m.cell + kSegGap + camValW;
			well(m, rx, w);
			// Decorative — it labels the number next to it, so it is drawn
			// rather than submitted as an item nothing would ever click.
			iconCamera(dl, ImVec2(std::floor(rx + kWellPad + m.cell * 0.5f), std::floor(m.cy)),
			           m.icon, kFg);

			ImGui::SetCursorScreenPos(ImVec2(rx + kWellPad + m.cell + kSegGap, m.y + kWellPad));
			ImGui::PushStyleColor(ImGuiCol_FrameBg,        IM_COL32(0, 0, 0, 0));
			ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, kHoverBg);
			ImGui::PushStyleColor(ImGuiCol_FrameBgActive,  kDownBg);
			ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, kCellRound);
			ImGui::SetNextItemWidth(camValW);
			if (ImGui::DragFloat("##vpCamSpeed", &ctx.editorConfig.EditorCameraSpeed,
			                     0.25f, 1.0f, 200.0f, "%.1f u/s") && ctx.editorCamera)
				ctx.editorCamera->setFlySpeed(ctx.editorConfig.EditorCameraSpeed);
			ImGui::PopStyleVar();
			ImGui::PopStyleColor(3);
			EditorWidgets::helpForKey("viewport.camera-speed");
			rx += w + kGroupGap;
		}

		// View preset. The label is READ from the camera, not remembered here:
		// an orbit out of Top is no longer Top, and a cell that kept saying so
		// would be lying about the projection under the cursor. A free
		// orthographic heading shows "Ortho" — still no lens, just no axis.
		{
			const float w = kWellPad * 2.0f + (labels ? viewW : m.cell);
			well(m, rx, w);
			const bool canView = ctx.editorCamera && !playing;
			using VP = EditorCamera::ViewPreset;
			const VP   preset = canView ? ctx.editorCamera->currentPreset() : VP::Perspective;
			const bool ortho  = canView && ctx.editorCamera->orthographic();
			// Locked to a scene camera, the cell says so and stays lit: the
			// presets below it would end the lock, and "why won't it fly" has
			// to be answerable from the bar.
			const bool through = st.lookThrough != HE::UUID{};
			const char* viewLabel = through ? "Camera"
			                      : (ortho && preset == VP::Perspective)
			                        ? "Ortho" : EditorCamera::presetName(preset);
			if (cell(m, rx + kWellPad, w - kWellPad * 2.0f, "##vpView", iconEye,
			         labels ? viewLabel : nullptr, ortho || through, canView,
			         "View — Perspective, or an orthographic Top / Front / Side view",
			         "viewport.view"))
				ImGui::OpenPopup("##vpViewPopup");
			if (ImGui::BeginPopup("##vpViewPopup"))
			{
				if (ctx.editorCamera) viewPopup(*ctx.editorCamera);
				lookThroughRows(ctx, st);
				ImGui::EndPopup();
			}
			rx += w + kGroupGap;
		}

		// View mode. Lit is the resting state, so the cell only lights up when
		// the scene is drawn some other way — the one case where "why does my
		// scene look like that" needs answering from across the room. Stays
		// live in play mode: it is a renderer flag, not a camera one, and a
		// wireframe view of the running scene is a legitimate thing to want.
		{
			const float w = kWellPad * 2.0f + (labels ? modeW : m.cell);
			well(m, rx, w);
			const bool  gb        = HE::viewModeIsGBuffer(st.viewMode);
			const char* modeLabel = gb ? "G-Buffer" : HE::viewModeName(st.viewMode);
			if (cell(m, rx + kWellPad, w - kWellPad * 2.0f, "##vpViewMode", iconShading,
			         labels ? modeLabel : nullptr, st.viewMode != HE::ViewMode::Lit, true,
			         "View mode — Lit, Unlit, Wireframe, or one G-buffer attachment",
			         "viewport.viewmode"))
				ImGui::OpenPopup("##vpViewModePopup");
			if (ImGui::BeginPopup("##vpViewModePopup"))
			{
				viewModePopup(ctx, st.viewMode);
				ImGui::EndPopup();
			}
			rx += w + kGroupGap;
		}

		// Show flags. Lit up whenever any switch is away from its DEFAULT, for
		// the same reason the view-mode cell is: "where did my colliders go"
		// has to be answerable from the bar. Against the defaults and not
		// against "on": the stats readout defaults to off, and a cell that lit
		// up permanently over that would say nothing. Icon-only at every width
		// — the popup's headings say what it is, the cell only has to be
		// findable.
		{
			const float w = kWellPad * 2.0f + m.cell;
			well(m, rx, w);
			bool anyOff = false;
			{
				int n = 0;
				const ViewportPanel::ShowFlagField* fields = ViewportPanel::showFlagFields(n);
				const ViewportPanel::ShowFlags& f = ViewportPanel::showFlags();
				const ViewportPanel::ShowFlags  defaults{};
				for (int i = 0; i < n && !anyOff; ++i)
					anyOff = (f.*(fields[i].member)) != (defaults.*(fields[i].member));
			}
			if (cell(m, rx + kWellPad, m.cell, "##vpShow", iconLayers, nullptr, anyOff, true,
			         "Show — which overlays are drawn over the scene: grid, icons, colliders…",
			         "viewport.show"))
				ImGui::OpenPopup("##vpShowPopup");
			if (ImGui::BeginPopup("##vpShowPopup"))
			{
				showPopup(ctx);
				ImGui::EndPopup();
			}
			rx += w + kGroupGap;
		}

		// Options. The overflow target, so it is the one thing never dropped.
		well(m, rx, kWellPad * 2.0f + m.cell);
		if (cell(m, rx + kWellPad, m.cell, "##vpOptions", iconSliders, nullptr, false, true,
		         "Viewport options — snapping, gizmo, camera"))
			ImGui::OpenPopup("##vpOptionsPopup");
		if (ImGui::BeginPopup("##vpOptionsPopup"))
		{
			optionsPopup(ctx, st);
			ImGui::EndPopup();
		}
	}

	// Hand the rest of the window to the viewport image.
	ImGui::SetCursorScreenPos(ImVec2(origin.x, origin.y + m.bar));
}

} // namespace ViewportToolbar

#endif // HE_IMGUI_ENABLED
