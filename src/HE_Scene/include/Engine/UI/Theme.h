#pragma once
// Engine::UI::Theme (UI.md): what the whole application's widgets look like, the
// light/dark switch and the reader's text size.
#include <Engine/Content/Asset.h>
#include <Engine/EngineTypes.h>

namespace Engine::UI {

// What was asked for; System follows the desktop (and keeps following it).
HE_ENGINE_ENUM(ThemePreference, "UI", Light, Dark, System)
// What it resolved to, never System.
HE_ENGINE_ENUM(ThemeMode, "UI", Light, Dark)

namespace Theme {

// Every colour-role binding takes the new theme at once; false when the asset
// is missing or unreadable.
bool set(const Content::ThemeAsset& theme);
void setPreference(ThemePreference preference);
ThemePreference preference();
ThemeMode mode();
// 1 = as authored, clamped to 0.5..3; scales text only.
void  setFontScale(float scale);
float fontScale();

} // namespace Theme

} // namespace Engine::UI
