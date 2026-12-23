#pragma once
#include <cstdint>

enum class UIRenderMode : uint8_t { ScreenSpace = 0, WorldSpace = 1 };

namespace HE { enum class UICanvasScaleMode : uint8_t; }   // UIWidget/UIWidgetTree.h

struct UICanvasComponent {
    float        width      = 1920.0f;
    float        height     = 1080.0f;
    UIRenderMode renderMode = UIRenderMode::ScreenSpace;
    bool         active     = true;
    // How width x height meets a screen of another shape: the widgets' own modes.
    // The default is Stretch (0): each axis on its own, which distorts. The others
    // scale both axes alike. Anchors sit on the real screen edges either way.
    HE::UICanvasScaleMode scaleMode{};
};
