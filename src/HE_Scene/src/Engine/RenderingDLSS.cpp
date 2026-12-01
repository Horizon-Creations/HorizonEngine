#include <Engine/Rendering/DLSS.h>
#include "HorizonScene/EngineApi.h"   // HE::api::settings — the store the player's choice lives in
#include <Diagnostics/Logger.h>
#include <algorithm>

namespace Engine::Rendering::DLSS::Upscaling {

namespace settings = HE::api::settings;

namespace {

constexpr const char* kName = "DLSS";

// The store spells DLSS's native-resolution mode the way every upscaler shares
// it ("NativeAA"); the public enum calls it what NVIDIA calls it.
const char* storeName(DLSSUpscalingMode m)
{
    return m == DLSSUpscalingMode::DLAA ? "NativeAA" : enumName(m).c_str();
}

bool fromStore(const std::string& s, DLSSUpscalingMode& out)
{
    if (s == "NativeAA") { out = DLSSUpscalingMode::DLAA; return true; }
    return enumFromName(s, out) && out != DLSSUpscalingMode::Off;
}

} // namespace

bool isAvailable() { return settings::isUpscalerAvailable(kName); }

std::vector<DLSSUpscalingMode> availableModes()
{
    std::vector<DLSSUpscalingMode> out{ DLSSUpscalingMode::Off };
    if (!isAvailable()) return out;
    for (const std::string& s : settings::upscalerModes())
        if (DLSSUpscalingMode m; fromStore(s, m)) out.push_back(m);
    return out;
}

void setMode(DLSSUpscalingMode mode)
{
    if (mode == DLSSUpscalingMode::Off)
    {
        // Off on DLSS switches upscaling off only when DLSS is what runs: it must
        // not turn off FSR that another part of the menu chose.
        if (settings::upscaler() == kName) settings::setUpscaler("Off");
        return;
    }
    const std::vector<DLSSUpscalingMode> modes = availableModes();
    if (std::find(modes.begin(), modes.end(), mode) == modes.end())
    {
        HE_LOG_WARN(Script, "Rendering.DLSS.Upscaling.setMode: %s is not available here — ignored "
                    "(availableModes lists what is)", enumName(mode).c_str());
        return;
    }
    settings::setUpscaler(kName);
    settings::setUpscalerMode(storeName(mode));
}

DLSSUpscalingMode mode()
{
    if (settings::upscaler() != kName) return DLSSUpscalingMode::Off;
    DLSSUpscalingMode m = DLSSUpscalingMode::Off;
    return fromStore(settings::upscalerMode(), m) ? m : DLSSUpscalingMode::Off;
}

} // namespace Engine::Rendering::DLSS::Upscaling
