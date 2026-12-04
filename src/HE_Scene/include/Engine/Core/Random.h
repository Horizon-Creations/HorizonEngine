#pragma once
// Engine::Core::Random (Core.md): one process-wide generator with a fixed
// default seed, so a run is reproducible until setSeed.

namespace Engine::Core::Random {

void  setSeed(int seed);
float value();                          // [0, 1)
float range(float min, float max);      // [min, max), swapped if min > max
int   rangeInt(int min, int max);       // both ends inclusive
bool  chance(float probability);        // clamped to [0, 1]

} // namespace Engine::Core::Random
