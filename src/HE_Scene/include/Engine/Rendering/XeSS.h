#pragma once
// Engine::Rendering::XeSS: Intel XeSS — upscaling and frame generation (docs/engine-api-inventory/Rendering.md). One
// enum per feature of this technology; the modes listed are the engine's, and
// availableModes() says which this machine runs.
#include <Engine/EngineTypes.h>
#include <vector>

namespace Engine::Rendering::XeSS {

HE_ENGINE_ENUM(XeSSUpscalingMode, "Rendering.XeSS",
               Off, NativeAA, Quality, Balanced, Performance, UltraPerformance)
HE_ENGINE_ENUM(XeSSFrameGenMode, "Rendering.XeSS", Off, X2)

namespace Upscaling {
// Whether XeSS can upscale on this machine.
bool isAvailable();
// The modes setMode accepts here, Off first. Only Off where XeSS does not run.
std::vector<XeSSUpscalingMode> availableModes();
// Any mode but Off makes XeSS the active upscaler (the others switch off); Off
// switches upscaling off when XeSS is the active one. NativeAA renders at native resolution (anti-aliasing only).
// A mode outside availableModes() warns and changes nothing.
void setMode(XeSSUpscalingMode mode);
// The effective mode: Off while XeSS is not the active upscaler.
XeSSUpscalingMode mode();
} // namespace Upscaling

namespace FrameGen {
// Frame generation belongs to its upscaler: available while XeSS is the
// active upscaler and this machine runs XeSS's frame generation.
bool isAvailable();
std::vector<XeSSFrameGenMode> availableModes();
void setMode(XeSSFrameGenMode mode);
XeSSFrameGenMode mode();
} // namespace FrameGen

} // namespace Engine::Rendering::XeSS
