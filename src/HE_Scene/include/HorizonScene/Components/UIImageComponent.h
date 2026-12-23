#pragma once
#include <Types/UUID.h>
#include <Math/Math.h>

struct UIImageComponent {
    HE::UUID  materialAssetId;   // wins over the texture: it owns the pixels
    glm::vec4 tint = {1.0f, 1.0f, 1.0f, 1.0f};

    HE::UUID  textureAssetId;    // drawn tinted; nil = a plain tinted rectangle
    // The part of the texture that is shown, (0,0) = the picture's top left.
    glm::vec2 uvMin = {0.0f, 0.0f};
    glm::vec2 uvMax = {1.0f, 1.0f};
    // Nine-slice borders as left, top, right, bottom in the texture's own pixels,
    // drawn like the widget Image's (HE::UIImage): the corners keep that many
    // pixels on screen, only what is between them stretches. All 0 = stretched whole.
    glm::vec4 slice = {0.0f, 0.0f, 0.0f, 0.0f};
    bool      pixelated = false; // hard-edged texels instead of smooth ones
};
