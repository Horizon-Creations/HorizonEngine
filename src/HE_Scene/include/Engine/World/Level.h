#pragma once
// Engine::World::Level: loading levels (World.md; "Level" is the one name, owner
// decision 2026-12-01).
#include <Engine/Content/Asset.h>

namespace Engine::World::Level {

// Replace the current level with `level` (at the next frame boundary). With
// `hidden`, it loads in the background and activatePending() swaps it in.
void load(const Content::LevelAsset& level, bool hidden = false);

} // namespace Engine::World::Level
