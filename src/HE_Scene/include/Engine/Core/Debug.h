#pragma once
// Engine::Core::Debug (Core.md): world-space debug shapes, drawn for `seconds`
// (0 = exactly one frame), in the editor and the packaged game alike.
#include <Engine/EngineTypes.h>

namespace Engine::Core::Debug {

void drawLine(Vec3 from, Vec3 to, Color color = Color(1, 1, 0, 1), float seconds = 0);
void drawSphere(Vec3 center, float radius = 1, Color color = Color(1, 1, 0, 1), float seconds = 0);
// An axis-aligned box between two corners.
void drawBox(Vec3 min, Vec3 max, Color color = Color(1, 1, 0, 1), float seconds = 0);
// Removes every shape still waiting to be drawn.
void clearDrawings();
// Diagnostic: the trail field's resident 128 m pages.
int  trailPageCount();

} // namespace Engine::Core::Debug
