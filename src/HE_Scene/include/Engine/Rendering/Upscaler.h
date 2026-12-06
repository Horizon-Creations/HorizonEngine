#pragma once
// Engine::Rendering: which upscaling technology runs (Rendering.md). Each
// technology has its own module (Engine::Rendering::DLSS, FSR, XeSS, MetalFX) with
// its own modes; this is the one choice between them, for an options menu.
#include <Engine/EngineTypes.h>
#include <vector>

namespace Engine::Rendering {

HE_ENGINE_ENUM(Upscaler, "Rendering", Off, FSR, DLSS, XeSS, MetalFX)

// The technology running now (Off: none).
Upscaler activeUpscaler();
// The technologies this machine runs, Off first.
std::vector<Upscaler> availableUpscalers();
// Make `upscaler` the active one, keeping its quality mode; Off switches
// upscaling off. One this machine does not run warns and changes nothing.
void setActiveUpscaler(Upscaler upscaler);

} // namespace Engine::Rendering
