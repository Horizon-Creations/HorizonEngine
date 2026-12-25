#pragma once
#include <Math/Math.h>
#include <cstdint>
#include <string>

struct UITextComponent {
    std::string text     = "Text";
    float       fontSize = 14.0f;
    glm::vec4   color    = {1.0f, 1.0f, 1.0f, 1.0f};

    // Where the text sits in the element: 0/1/2 = left/centre/right and
    // top/middle/bottom. -1 = left, but centred on a button (its label).
    int         alignH   = -1;
    int         alignV   = 1;

    // A text in another language is often longer. wrap breaks it into lines at the
    // element's width; shrinkToFit draws it smaller until it fits the element, down
    // to half its size. Both together: lines first, then smaller.
    bool        wrap         = false;
    bool        shrinkToFit  = false;

    // Behind the letters, in canvas units; both off by default.
    bool        shadow       = false;
    glm::vec2   shadowOffset = {2.0f, 2.0f};
    glm::vec4   shadowColor  = {0.0f, 0.0f, 0.0f, 0.6f};
    float       outlineWidth = 0.0f;                      // 0 = none
    glm::vec4   outlineColor = {0.0f, 0.0f, 0.0f, 1.0f};

    // Optional Font asset (content-relative path) for this text; empty = the
    // shared default UI font. Resolved to fontAtlasKey during UI extraction,
    // mirroring UIElement.h:698-701.
    std::string font;
    uint32_t    fontAtlasKey = 0; // transient: baked-atlas key (not serialized)

    // Transient: the `font` value fontAtlasKey was last resolved against (not
    // serialized). extract() only re-resolves when this differs from `font`, so
    // a stale path or a TTF that fails to bake costs one disk probe / one failed
    // bake, not one per frame — see UISystem.cpp's extract().
    std::string resolvedFont;
};
