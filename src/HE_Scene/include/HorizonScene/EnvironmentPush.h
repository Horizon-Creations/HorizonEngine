#pragma once
#include <Renderer/IRenderer.h>

struct EnvironmentComponent;
struct SeasonSky;

namespace HE {

// Build the renderer's EnvironmentSettings from a scene's Sky (EnvironmentComponent).
// The editor viewport and the packaged game runtime are supposed to render the SAME
// world, so this field map exists exactly once — it used to be copy-pasted into both
// (EditorApplication::pushEnvironment and GameApplication::OnRender) and could drift
// silently with every new sky knob.
//
// !! MUTATES `env` !!  It looks like a builder, but with dayNightCycle + autoAdvance
// set it ADVANCES timeOfDay (and, when moonPhaseAuto, moonPhase) by `dt`. It is a
// per-frame TICK: call it exactly ONCE per frame per app, and pass dt = 0 for a pure
// read (the editor's headless dump does that).
//
// Callers handle the no-Sky case themselves: no Sky entity → push
// EnvironmentSettings{ .skyEnabled = false } so the backend skips the sky pass.
IRenderer::EnvironmentSettings makeEnvironmentSettings(EnvironmentComponent& env, float dt);

// ── Seasons (Thema 330, docs/seasons-plan-2026-12-04.md) ─────────────────────
// The sky of `season` (any value, it is folded into the year): the Sky's two
// neighbouring seasonSky entries blended by the part after the point, winter
// back into spring. A whole number returns that entry exactly.
SeasonSky seasonSkyAt(const EnvironmentComponent& env, float season);

// The sun's clock for a season whose share of the day with the sun up is `daylight`
// (0.5 = summer = unchanged): the authored time of day, bent so that noon and midnight
// stay where they are and sunrise / sunset lie daylight/2 before and after noon.
float seasonDayTime(float timeOfDay, float daylight);

// Moves the season to `target` over `seconds`, the short way round the year (3.5
// to 0.5 runs forward through spring). 0 seconds or less sets it at once.
void fadeSeason(EnvironmentComponent& env, float target, float seconds);

// Per-frame: advances a running fade and keeps `season` inside 0..4. A season
// somebody set since the last tick ends the fade (the newer wish wins).
void tickSeason(EnvironmentComponent& env, float dt);

} // namespace HE
