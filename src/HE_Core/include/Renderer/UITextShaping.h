#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include <Types/Defines.h>

// What a line of text needs besides its glyphs when it is not Latin: where Chinese and Japanese may break,
// how Arabic letters join, and in which order a line with Hebrew or Arabic in it is drawn (UIFont.cpp calls
// all of it; docs/localization-2026-12-25.md).
//
// shortcut: no OpenType shaping. Arabic joins through the presentation forms (U+FB50, U+FE70), which covers
// Arabic, Persian and Urdu; Devanagari and its relatives need HarfBuzz, and Thai breaks at spaces or, in a
// word too long for the line, between any two letters (a dictionary would do better).
namespace HE {

// One character of a line as it is drawn.
struct UIShapedChar
{
    std::uint32_t cp    = 0;   // the form to draw; 0 = nothing (the second half of a ligature, a joiner)
    std::size_t   byte  = 0;   // where the character starts in the text
    std::uint8_t  level = 0;   // odd = right to left
    bool          mark  = false;   // sits on the letter before it and takes no room
};

// Is there anything right-to-left in it? Everything below is for text that says yes; the rest never pays.
HE_API bool uiHasRtl(const std::string& s);
// Does the text read from right to left: is its first letter a Hebrew or Arabic one?
HE_API bool uiReadsRtl(const std::string& s);
// The characters in the order they are written, Arabic letters in their joined forms.
HE_API std::vector<UIShapedChar> uiShapeText(const std::string& s);
// One line's characters in the order they are drawn, left to right (the Unicode bidirectional algorithm
// without its explicit embeddings). A mark stays behind its letter.
// shortcut: no bracket pairs (rule N0); a bracket at the seam of two directions can face the wrong way.
HE_API std::vector<UIShapedChar> uiVisualOrder(std::vector<UIShapedChar> line, bool rtl);

// May a line end between the character at byte `i` and the next one, without a space? True next to a Chinese
// or Japanese character, except before what may not start a line (、。」) or after what may not end one (「（).
HE_API bool uiMayBreakAfter(const std::string& s, std::size_t i);
// The next place a caret or a forced break may stand: past the character at `i` and the marks on it.
HE_API std::size_t uiNextCluster(const std::string& s, std::size_t i);

} // namespace HE
