// Engine::Rendering::{DLSS, FSR, XeSS, MetalFX} and the choice between them
// (Thema 360, Rendering.md). One shape for all four technologies, written once:
// each forwards to the player's settings store (HE::impl::settings), which keeps
// the choice, saves it and pushes it to the renderer every frame. The store keeps
// ONE quality mode, so switching technology keeps the mode the player chose.
#include <Engine/Rendering/Upscaler.h>
#include <Engine/Rendering/DLSS.h>
#include <Engine/Rendering/FSR.h>
#include <Engine/Rendering/XeSS.h>
#include <Engine/Rendering/MetalFX.h>
#include "HorizonScene/EngineApi.h"
#include <Diagnostics/Logger.h>
#include <algorithm>
#include <string>

namespace Engine::Rendering {

namespace settings = HE::impl::settings;

namespace {

// The store spells the native-resolution mode "NativeAA" for every technology;
// DLSS's enum calls it DLAA. Every other entry has the same name in both.
template <typename Mode>
std::string storeModeName(Mode m)
{
    const std::string& n = enumName(m);
    return n == "DLAA" ? std::string("NativeAA") : n;
}

template <typename Mode>
bool modeFromStore(const std::string& s, Mode& out)
{
    if (s == "NativeAA" && (enumFromName("DLAA", out) || enumFromName("NativeAA", out))) return true;
    return enumFromName(s, out) && enumName(out) != "Off";
}

template <typename Mode>
bool contains(const std::vector<Mode>& v, Mode m) { return std::find(v.begin(), v.end(), m) != v.end(); }

void refused(const char* row, const std::string& what)
{
    HE_LOG_WARN(Script, "%s: %s is not available here — ignored (availableModes lists what is)",
                row, what.c_str());
}

// ── Upscaling ─────────────────────────────────────────────────────────────────
template <typename Mode>
struct UpscalingOf
{
    const char* tech;   // the store's name: "DLSS", "FSR", "XeSS", "MetalFX"

    bool isAvailable() const { return settings::isUpscalerAvailable(tech); }

    std::vector<Mode> availableModes() const
    {
        std::vector<Mode> out{ Mode{} };   // Off
        if (!isAvailable()) return out;
        for (const std::string& s : settings::upscalerModes())
            if (Mode m; modeFromStore(s, m) && !contains(out, m)) out.push_back(m);
        return out;
    }

    void setMode(Mode mode, const char* row) const
    {
        if (enumName(mode) == "Off")
        {
            // Only when this technology is what runs: Off on DLSS must not turn
            // off the FSR another part of the menu chose.
            if (settings::upscaler() == tech) settings::setUpscaler("Off");
            return;
        }
        if (!contains(availableModes(), mode)) { refused(row, enumName(mode)); return; }
        settings::setUpscaler(tech);
        settings::setUpscalerMode(storeModeName(mode));
    }

    Mode mode() const
    {
        if (settings::upscaler() != tech) return Mode{};
        Mode m{};
        return modeFromStore(settings::upscalerMode(), m) ? m : Mode{};
    }
};

// ── Frame generation: it belongs to the active upscaler ──────────────────────
template <typename Mode>
struct FrameGenOf
{
    const char* tech;

    bool isAvailable() const { return settings::upscaler() == tech && settings::isFrameGenerationAvailable(); }

    std::vector<Mode> availableModes() const
    {
        std::vector<Mode> out{ Mode{} };   // Off
        if (!isAvailable()) return out;
        for (int mult : settings::frameGenerationModes())   // multipliers above 1
            if (Mode m; enumFromName("X" + std::to_string(mult), m)) out.push_back(m);
        return out;
    }

    void setMode(Mode mode, const char* row) const
    {
        if (enumName(mode) == "Off")
        {
            if (settings::upscaler() == tech) settings::setFrameGeneration(1);
            return;
        }
        if (!contains(availableModes(), mode)) { refused(row, enumName(mode)); return; }
        settings::setFrameGeneration(std::stoi(enumName(mode).substr(1)));   // "X3" → 3
    }

    Mode mode() const
    {
        if (!isAvailable()) return Mode{};
        Mode m{};
        const int mult = settings::frameGeneration();
        return mult > 1 && enumFromName("X" + std::to_string(mult), m) ? m : Mode{};
    }
};

// ── Low latency: the GPU's (NVIDIA Reflex with OnBoost, AMD Anti-Lag 2 without) ─
template <typename Mode>
struct LowLatencyOf
{
    bool reflex;   // DLSS's is Reflex, FSR's is Anti-Lag 2

    bool isAvailable() const
    {
        if (!settings::isLowLatencyAvailable()) return false;
        const auto modes = settings::lowLatencyModes();
        const bool hasBoost = std::find(modes.begin(), modes.end(), "OnBoost") != modes.end();
        return hasBoost == reflex;   // Reflex offers OnBoost, Anti-Lag 2 does not
    }

    std::vector<Mode> availableModes() const
    {
        std::vector<Mode> out{ Mode{} };   // Off
        if (!isAvailable()) return out;
        for (const std::string& s : settings::lowLatencyModes())
            if (Mode m; enumFromName(s, m) && !contains(out, m)) out.push_back(m);
        return out;
    }

    void setMode(Mode mode, const char* row) const
    {
        if (!contains(availableModes(), mode)) { refused(row, enumName(mode)); return; }
        settings::setLowLatency(enumName(mode));
    }

    Mode mode() const
    {
        Mode m{};
        return isAvailable() && enumFromName(settings::lowLatency(), m) ? m : Mode{};
    }
};

} // namespace

// ── The choice between them ──────────────────────────────────────────────────
Upscaler activeUpscaler()
{
    Upscaler u{};
    return enumFromName(settings::upscaler(), u) ? u : Upscaler::Off;
}

std::vector<Upscaler> availableUpscalers()
{
    std::vector<Upscaler> out;
    for (const std::string& n : settings::upscalers())   // "Off" first
        if (Upscaler u; enumFromName(n, u)) out.push_back(u);
    return out;
}

void setActiveUpscaler(Upscaler upscaler)
{
    const std::vector<Upscaler> avail = availableUpscalers();
    if (!contains(avail, upscaler))
    {
        refused("Rendering.setActiveUpscaler", enumName(upscaler));
        return;
    }
    settings::setUpscaler(enumName(upscaler));
}

// ── The four technologies ────────────────────────────────────────────────────
#define HE_RENDERING_UPSCALING(TECH)                                                           \
    namespace TECH::Upscaling {                                                                \
    static const UpscalingOf<TECH##UpscalingMode> kU{ #TECH };                                 \
    bool isAvailable() { return kU.isAvailable(); }                                            \
    std::vector<TECH##UpscalingMode> availableModes() { return kU.availableModes(); }          \
    void setMode(TECH##UpscalingMode m) { kU.setMode(m, "Rendering." #TECH ".Upscaling.setMode"); } \
    TECH##UpscalingMode mode() { return kU.mode(); }                                           \
    }                                                                                          \
    namespace TECH::FrameGen {                                                                 \
    static const FrameGenOf<TECH##FrameGenMode> kF{ #TECH };                                   \
    bool isAvailable() { return kF.isAvailable(); }                                            \
    std::vector<TECH##FrameGenMode> availableModes() { return kF.availableModes(); }           \
    void setMode(TECH##FrameGenMode m) { kF.setMode(m, "Rendering." #TECH ".FrameGen.setMode"); } \
    TECH##FrameGenMode mode() { return kF.mode(); }                                            \
    }

#define HE_RENDERING_LOW_LATENCY(TECH, REFLEX)                                                 \
    namespace TECH::LowLatency {                                                               \
    static const LowLatencyOf<TECH##LowLatencyMode> kL{ REFLEX };                              \
    bool isAvailable() { return kL.isAvailable(); }                                            \
    std::vector<TECH##LowLatencyMode> availableModes() { return kL.availableModes(); }         \
    void setMode(TECH##LowLatencyMode m) { kL.setMode(m, "Rendering." #TECH ".LowLatency.setMode"); } \
    TECH##LowLatencyMode mode() { return kL.mode(); }                                          \
    }

HE_RENDERING_UPSCALING(DLSS)
HE_RENDERING_UPSCALING(FSR)
HE_RENDERING_UPSCALING(XeSS)
HE_RENDERING_UPSCALING(MetalFX)
HE_RENDERING_LOW_LATENCY(DLSS, true)
HE_RENDERING_LOW_LATENCY(FSR, false)

#undef HE_RENDERING_UPSCALING
#undef HE_RENDERING_LOW_LATENCY

// DLSS's dynamic multi frame generation.
namespace DLSS::FrameGen {
bool isDynamicAvailable() { return settings::upscaler() == "DLSS" && settings::isFrameGenerationDynamicAvailable(); }
void setDynamic(bool on)  { settings::setFrameGenerationDynamic(on); }
bool isDynamic()          { return settings::upscaler() == "DLSS" && settings::frameGenerationDynamic(); }
}

} // namespace Engine::Rendering
