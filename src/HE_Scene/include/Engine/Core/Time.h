#pragma once
// Engine::Core::Time: the game clock (Core.md). Seconds; the deltas and elapsed
// are SCALED (0 while paused or hit-stopped), the unscaled twins are not.

namespace Engine::Core::Time {

float  deltaTime();
float  unscaledDeltaTime();
// Double, so a long session keeps its precision.
double elapsed();
double unscaledElapsed();
int    frameCount();

// Clamped to [0, 5]. A pause or a hit-stop overrides it without erasing it.
void  setTimeScale(float scale);
float timeScale();
// 0 during a pause or hit-stop, else timeScale().
float effectiveScale();

// The script's pause; resume() lifts only that one (never the window's
// focus-lost pause).
void pause();
void resume();
bool isPaused();
// Freezes the clock for `seconds` of real time; a re-trigger keeps the longer one.
void hitStop(float seconds);
bool isFrozen();

} // namespace Engine::Core::Time
