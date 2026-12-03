#pragma once
// Engine::Rendering::MetalFX: Apple MetalFX — upscaling and frame interpolation (docs/engine-api-inventory/Rendering.md). One
// enum per feature of this technology; the modes listed are the engine's, and
// availableModes() says which this machine runs.
#include <Engine/EngineTypes.h>
#include <vector>

namespace Engine::Rendering::MetalFX {

HE_ENGINE_ENUM(MetalFXUpscalingMode, "Rendering.MetalFX",
               Off, NativeAA, Quality, Balanced, Performance, UltraPerformance)
HE_ENGINE_ENUM(MetalFXFrameGenMode, "Rendering.MetalFX", Off, X2)

namespace Upscaling {
// Whether MetalFX can upscale on this machine.
bool isAvailable();
// The modes setMode accepts here, Off first. Only Off where MetalFX does not run.
std::vector<MetalFXUpscalingMode> availableModes();
// Any mode but Off makes MetalFX the active upscaler (the others switch off); Off
// switches upscaling off when MetalFX is the active one. NativeAA renders at native resolution (anti-aliasing only).
// A mode outside availableModes() warns and changes nothing.
void setMode(MetalFXUpscalingMode mode);
// The effective mode: Off while MetalFX is not the active upscaler.
MetalFXUpscalingMode mode();
} // namespace Upscaling

namespace FrameGen {
// Frame generation belongs to its upscaler: available while MetalFX is the
// active upscaler and this machine runs MetalFX's frame generation.
bool isAvailable();
std::vector<MetalFXFrameGenMode> availableModes();
void setMode(MetalFXFrameGenMode mode);
MetalFXFrameGenMode mode();
} // namespace FrameGen

} // namespace Engine::Rendering::MetalFX
