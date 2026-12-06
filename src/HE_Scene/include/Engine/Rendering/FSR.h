#pragma once
// Engine::Rendering::FSR: AMD FidelityFX Super Resolution — upscaling, frame generation, Anti-Lag 2 (docs/engine-api-inventory/Rendering.md). One
// enum per feature of this technology; the modes listed are the engine's, and
// availableModes() says which this machine runs.
#include <Engine/EngineTypes.h>
#include <vector>

namespace Engine::Rendering::FSR {

HE_ENGINE_ENUM(FSRUpscalingMode, "Rendering.FSR",
               Off, NativeAA, Quality, Balanced, Performance, UltraPerformance)
HE_ENGINE_ENUM(FSRFrameGenMode, "Rendering.FSR", Off, X2)
// AMD Anti-Lag 2: it depends on the GPU, not on the active upscaler.
HE_ENGINE_ENUM(FSRLowLatencyMode, "Rendering.FSR", Off, On)

namespace Upscaling {
// Whether FSR can upscale on this machine.
bool isAvailable();
// The modes setMode accepts here, Off first. Only Off where FSR does not run.
std::vector<FSRUpscalingMode> availableModes();
// Any mode but Off makes FSR the active upscaler (the others switch off); Off
// switches upscaling off when FSR is the active one. NativeAA renders at native resolution (anti-aliasing only).
// A mode outside availableModes() warns and changes nothing.
void setMode(FSRUpscalingMode mode);
// The effective mode: Off while FSR is not the active upscaler.
FSRUpscalingMode mode();
} // namespace Upscaling

namespace FrameGen {
// Frame generation belongs to its upscaler: available while FSR is the
// active upscaler and this machine runs FSR's frame generation.
bool isAvailable();
std::vector<FSRFrameGenMode> availableModes();
void setMode(FSRFrameGenMode mode);
FSRFrameGenMode mode();
} // namespace FrameGen

namespace LowLatency {
bool isAvailable();
std::vector<FSRLowLatencyMode> availableModes();
void setMode(FSRLowLatencyMode mode);
FSRLowLatencyMode mode();
} // namespace LowLatency

} // namespace Engine::Rendering::FSR
