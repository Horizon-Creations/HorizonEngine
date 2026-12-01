#pragma once
// Engine::Rendering::DLSS: NVIDIA DLSS — upscaling (docs/engine-api-inventory/Rendering.md).
// Frame generation and low latency follow in the Rendering pilot (Thema 360, step 4).
#include <Engine/EngineTypes.h>
#include <vector>

namespace Engine::Rendering::DLSS {

// DLAA is DLSS at native resolution (anti-aliasing only).
HE_ENGINE_ENUM(DLSSUpscalingMode, "Rendering.DLSS",
               Off, DLAA, Quality, Balanced, Performance, UltraPerformance)

namespace Upscaling {

// Whether DLSS can upscale on this machine (an NVIDIA GPU and a backend that runs it).
bool isAvailable();
// The modes setMode accepts here, Off first. Only Off where DLSS does not run.
std::vector<DLSSUpscalingMode> availableModes();
// Any mode but Off makes DLSS the active upscaler (the others switch off);
// Off switches upscaling off when DLSS is the active one. A mode outside
// availableModes() warns and changes nothing. Saved with Engine::Settings::save().
void setMode(DLSSUpscalingMode mode);
// The effective mode: Off while DLSS is not the active upscaler.
DLSSUpscalingMode mode();

} // namespace Upscaling
} // namespace Engine::Rendering::DLSS
