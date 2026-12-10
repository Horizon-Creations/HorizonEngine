#pragma once
// Engine::Rendering::DLSS: NVIDIA DLSS — upscaling, frame generation, Reflex low latency (docs/engine-api-inventory/Rendering.md). One
// enum per feature of this technology; the modes listed are the engine's, and
// availableModes() says which this machine runs.
#include <Engine/EngineTypes.h>
#include <vector>

namespace Engine::Rendering::DLSS {

HE_ENGINE_ENUM(DLSSUpscalingMode, "Rendering.DLSS",
               Off, DLAA, Quality, Balanced, Performance, UltraPerformance)
HE_ENGINE_ENUM(DLSSFrameGenMode, "Rendering.DLSS", Off, X2, X3, X4, X5, X6)
// NVIDIA Reflex: it depends on the GPU, not on the active upscaler.
HE_ENGINE_ENUM(DLSSLowLatencyMode, "Rendering.DLSS", Off, On, OnBoost)

namespace Upscaling {
// Whether DLSS can upscale on this machine.
bool isAvailable();
// The modes setMode accepts here, Off first. Only Off where DLSS does not run.
std::vector<DLSSUpscalingMode> availableModes();
// Any mode but Off makes DLSS the active upscaler (the others switch off); Off
// switches upscaling off when DLSS is the active one. DLAA is DLSS at native resolution.
// A mode outside availableModes() warns and changes nothing.
void setMode(DLSSUpscalingMode mode);
// The effective mode: Off while DLSS is not the active upscaler.
DLSSUpscalingMode mode();
} // namespace Upscaling

namespace FrameGen {
// Frame generation belongs to its upscaler: available while DLSS is the
// active upscaler and this machine runs DLSS's frame generation.
bool isAvailable();
std::vector<DLSSFrameGenMode> availableModes();
void setMode(DLSSFrameGenMode mode);
DLSSFrameGenMode mode();
// NVIDIA dynamic multi frame generation: the multiplier follows the display's
// rate, the mode is the most it may use.
bool isDynamicAvailable();
void setDynamic(bool on);
bool isDynamic();
} // namespace FrameGen

namespace LowLatency {
bool isAvailable();
std::vector<DLSSLowLatencyMode> availableModes();
void setMode(DLSSLowLatencyMode mode);
DLSSLowLatencyMode mode();
} // namespace LowLatency

} // namespace Engine::Rendering::DLSS
