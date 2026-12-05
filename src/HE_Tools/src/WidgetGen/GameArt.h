// The art the game building blocks are dressed in: a medieval set, as an
// example of a look a game restyles. Textures are drawn here, not painted, for
// the reason the widgets are generated: a blob nobody can review is not a
// library. The two fonts are IM Fell English (OFL, EditorDeps/Fonts).
#pragma once

#include <filesystem>

namespace GameArt
{
// Engine paths, as an element's Texture or Font property names them.
inline constexpr const char* kParchment = "Engine/UI/Medieval/Parchment.hasset";   // 9-slice, 28
inline constexpr const char* kPlaque    = "Engine/UI/Medieval/Plaque.hasset";      // 9-slice, 12
inline constexpr const char* kFrame     = "Engine/UI/Medieval/Frame.hasset";       // 9-slice, 8, hollow
inline constexpr const char* kSlot      = "Engine/UI/Medieval/Slot.hasset";        // 9-slice, 12
inline constexpr const char* kDivider   = "Engine/UI/Medieval/Divider.hasset";     // stretched
inline constexpr const char* kFont      = "Engine/UI/Medieval/IMFellEnglish.hasset";
inline constexpr const char* kFontCaps  = "Engine/UI/Medieval/IMFellEnglishSC.hasset";

inline constexpr float kParchmentSlice = 28.0f, kPlaqueSlice = 12.0f, kFrameSlice = 8.0f, kSlotSlice = 12.0f;

// Writes the seven assets into <engineContent>/UI/Medieval and the font shelf
// into <engineContent>/Fonts, reading the fonts from <fontsDir>. False when
// one could not be written or a font is missing.
bool write(const std::filesystem::path& engineContent, const std::filesystem::path& fontsDir);
}
