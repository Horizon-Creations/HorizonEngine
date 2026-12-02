#include "Project/ProjectSettings.h"
#include "Diagnostics/GlobalState.h"
#include "Diagnostics/Log.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdio>
#include <cctype>
#include <cmath>
#include <fstream>
#include <iterator>
#include <type_traits>

namespace HE {

namespace {

using json = nlohmann::json;

// Tolerant readers: a key that is missing or of the wrong type leaves the
// default in place. The file is hand-editable, and a typo in one number must
// not cost the other thirty.
template <class T>
void readNumber(const json& j, const char* key, T& out)
{
    const auto it = j.find(key);
    if (it == j.end() || !it->is_number()) return;
    double v = it->get<double>();
    if (!std::isfinite(v)) return;
    // Into a range every T here can hold before the cast — a 1e30 in the file
    // is a mistake, not a licence for undefined behaviour. clamp() narrows it
    // the rest of the way.
    v   = std::clamp(v, -1.0e9, 1.0e9);
    out = static_cast<T>(v);
}

void readBool(const json& j, const char* key, bool& out)
{
    const auto it = j.find(key);
    if (it != j.end() && it->is_boolean()) out = it->get<bool>();
}

void readString(const json& j, const char* key, std::string& out)
{
    const auto it = j.find(key);
    if (it != j.end() && it->is_string()) out = it->get<std::string>();
}

// A sub-object, or an empty one when the key is absent or not an object — so
// every reader below can run against it and land on its default.
const json& section(const json& j, const char* key)
{
    static const json kEmpty = json::object();
    const auto it = j.find(key);
    return (it != j.end() && it->is_object()) ? *it : kEmpty;
}

bool nearlyEqual(float a, float b)
{
    return std::fabs(a - b) <= 1e-6f * std::max(1.0f, std::max(std::fabs(a), std::fabs(b)));
}

// A NaN or infinity cannot be clamped into anything useful, so it becomes the
// field's own fallback; every clamp() step below then bounds the result.
float finiteOr(float v, float fallback) { return std::isfinite(v) ? v : fallback; }

// The graphics list's per-type work, picked by overload so one macro row does it
// for a bool, an int and a float alike.
bool fieldEqual(bool a, bool b)   { return a == b; }
bool fieldEqual(int a, int b)     { return a == b; }
bool fieldEqual(float a, float b) { return nearlyEqual(a, b); }
void readField(const json& j, const char* key, bool& v)  { readBool(j, key, v); }
void readField(const json& j, const char* key, int& v)   { readNumber(j, key, v); }
void readField(const json& j, const char* key, float& v) { readNumber(j, key, v); }
void clampFieldFor(bool&, double, double, bool) {}
void clampFieldFor(int& v, double lo, double hi, int)
{
    v = static_cast<int>(std::clamp(static_cast<double>(v), lo, hi));
}
void clampFieldFor(float& v, double lo, double hi, float fallback)
{
    v = static_cast<float>(std::clamp(static_cast<double>(finiteOr(v, fallback)), lo, hi));
}

// The three spellings the runtime accepts, and only those: anything else in
// the file would become "Windowed" in the game with no error anywhere, so it
// is corrected HERE, where somebody can still see it.
const char* const kWindowModes[] = { "Windowed", "Fullscreen", "Borderless" };

int roundToPowerOfTwo(int v)
{
    int p = 1;
    while (p * 2 <= v) p *= 2;
    // Nearest, not floor: 3500 is closer to 4096 than to 2048 and somebody who
    // typed it meant the bigger one.
    return (v - p) < (p * 2 - v) ? p : p * 2;
}

// A policy as the file spells it: the names of the set bits, in bit order, so
// two saves of the same policy are the same text.
json policyToJson(std::uint32_t mask)
{
    json arr = json::array();
    for (int i = 0; i < kAntiCheatResponseCount; ++i)
        if (mask & (1u << i)) arr.push_back(kAntiCheatResponseNames[i]);
    return arr;
}

// Missing or not an array = the default stays. An array is taken WHOLE, so
// `[]` really is "nothing but log" (§5.3) and not "the default again"; a
// name the engine does not know is skipped, a name it does is set. Log is put
// back by clamp() whatever the file said.
void readPolicy(const json& j, const char* key, std::uint32_t& out)
{
    const auto it = j.find(key);
    if (it == j.end() || !it->is_array()) return;
    std::uint32_t mask = 0;
    for (const json& e : *it)
    {
        if (!e.is_string()) continue;
        const std::string s = e.get<std::string>();
        for (int i = 0; i < kAntiCheatResponseCount; ++i)
            if (s == kAntiCheatResponseNames[i]) mask |= 1u << i;
    }
    out = mask;
}

bool rulesEqual(const std::vector<ProjectAntiCheatRule>& a,
                const std::vector<ProjectAntiCheatRule>& b)
{
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
    {
        if (a[i].name != b[i].name || a[i].level != b[i].level) return false;
        if (!nearlyEqual(a[i].min, b[i].min) || !nearlyEqual(a[i].max, b[i].max)
            || !nearlyEqual(a[i].maxPerSecond, b[i].maxPerSecond))
            return false;
    }
    return true;
}

} // namespace

// ─── ProjectAntiCheatRule ─────────────────────────────────────────────────────

int ProjectAntiCheatRule::levelIndex() const
{
    for (int i = 0; i < kAntiCheatLevelCount; ++i)
        if (level == kAntiCheatLevels[i]) return i;
    return 0;
}

// ─── ProjectSettings ──────────────────────────────────────────────────────────

bool ProjectSettings::isDefault() const
{
    return *this == ProjectSettings{};
}

namespace
{
bool graphicsEqual(const ProjectGraphics& a, const ProjectGraphics& b)
{
    if (a.enabled != b.enabled || a.preset != b.preset) return false;
#define HE_X(T, name, def, editorName, lo, hi) if (!fieldEqual(a.name, b.name)) return false;
    HE_PROJECT_GRAPHICS_FIELDS(HE_X)
#undef HE_X
    return true;
}
} // namespace

// ─── Quality presets ──────────────────────────────────────────────────────────
// One row per named preset, Low..Ultra in enum order. Every field here is written
// by applyQualityPreset() and compared by detectQualityPreset(), so a preset is
// exactly this table and nothing else. Tuned for "each step up costs visibly
// more and looks visibly better", not measured: the hardware benchmark that
// would pick one per machine is a later step (docs/engine-quality-settings-
// 2026-11-05.md), and it only needs setPreset to act on the answer.
namespace
{
struct PresetRow
{
    int   antiAliasing;      // AAMethod: 1 FXAA, 2 SMAA, 3 TAA
    float renderScale;
    bool  ssaoEnabled;
    bool  ssrEnabled;
    int   ssrQuality;
    bool  giEnabled;
    int   giShadowQuality;
    bool  giReflectionsEnabled;
    int   giReflQuality;
    int   giReflBounces;
    int   textureQuality;
    int   materialQuality;
    float shadowDistance;
    int   shadowCascades;
    int   shadowResolution;
    float particleDensity;   // VFX: High and Ultra draw every particle (the default, today)
};

constexpr PresetRow kPresetRows[4] = {
    // Low
    { 1, 0.75f, false, false, 0, false, 0, false, 0, 1, 0, 0, 100.0f, 2, 1024, 0.25f },
    // Medium
    { 2, 1.00f, true,  false, 1, false, 1, false, 1, 1, 1, 1, 200.0f, 3, 2048, 0.5f },
    // High
    { 2, 1.00f, true,  true,  1, true,  1, false, 1, 1, 2, 2, 250.0f, 3, 2048, 1.0f },
    // Ultra
    { 3, 1.00f, true,  true,  2, true,  2, true,  2, 2, 2, 2, 500.0f, 3, 4096, 1.0f },
};
} // namespace

const char* qualityPresetName(QualityPreset p)
{
    switch (p)
    {
        case QualityPreset::Low:    return "Low";
        case QualityPreset::Medium: return "Medium";
        case QualityPreset::High:   return "High";
        case QualityPreset::Ultra:  return "Ultra";
        case QualityPreset::Custom: return "Custom";
    }
    return "Custom";
}

bool qualityPresetFromName(const std::string& name, QualityPreset& out)
{
    const auto lower = [](std::string s)
    {
        for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return s;
    };
    const std::string n = lower(name);
    for (int i = 0; i < kQualityPresetCount; ++i)
    {
        const auto p = static_cast<QualityPreset>(i);
        if (n == lower(qualityPresetName(p))) { out = p; return true; }
    }
    return false;
}

namespace
{
// The three config.json readers behind one name, so the field list can expand
// to a single line per row.
bool readConfigValue(const GlobalState& c, const char* key, bool d)  { return c.getCustomConfigBool(key, d); }
int  readConfigValue(const GlobalState& c, const char* key, int d)   { return c.getCustomConfigInt(key, d); }
float readConfigValue(const GlobalState& c, const char* key, float d) { return c.getCustomConfigFloat(key, d); }
} // namespace

void readGraphicsFromConfig(ProjectGraphics& g, const GlobalState& cfg)
{
    // The default of a missing key is the struct's own (today's behaviour), not
    // whatever `g` holds: a project block may hold different numbers, and the
    // file the game was exported with is what it has always been drawn from.
    const ProjectGraphics defaults;
#define HE_X(T, name, def, editorName, lo, hi) g.name = readConfigValue(cfg, #editorName, defaults.name);
    HE_PROJECT_GRAPHICS_FIELDS(HE_X)
#undef HE_X
}

void applyQualityPreset(QualityPreset p, ProjectGraphics& g, ProjectShadowSettings& shadows)
{
    if (p == QualityPreset::Custom) return;
    const PresetRow& r = kPresetRows[static_cast<int>(p)];
    g.antiAliasing         = r.antiAliasing;
    g.renderScale          = r.renderScale;
    g.ssaoEnabled          = r.ssaoEnabled;
    g.ssrEnabled           = r.ssrEnabled;
    g.ssrQuality           = r.ssrQuality;
    g.giEnabled            = r.giEnabled;
    g.giShadowQuality      = r.giShadowQuality;
    g.giReflectionsEnabled = r.giReflectionsEnabled;
    g.giReflQuality        = r.giReflQuality;
    g.giReflBounces        = r.giReflBounces;
    g.textureQuality       = r.textureQuality;
    g.materialQuality      = r.materialQuality;
    shadows.distance       = r.shadowDistance;
    shadows.cascadeCount   = r.shadowCascades;
    shadows.resolution     = r.shadowResolution;
    g.particleDensity      = r.particleDensity;
    g.enabled = true;
    g.preset  = p;
}

QualityPreset recommendQualityPreset(const HardwareInfo& hw)
{
    if (!hw.gpu.valid() || hw.gpu.api == "Software") return QualityPreset::Low;

    const uint64_t vram = hw.gpu.vramMB;
    const uint64_t ram  = hw.ramTotalMB;
    const int      threads = hw.cpuThreads;

    QualityPreset byGpu;
    if (hw.gpu.vendor == "Apple")                     // unified memory: the host's RAM is the budget
        byGpu = ram >= 32000 ? QualityPreset::Ultra : ram >= 16000 ? QualityPreset::High : QualityPreset::Medium;
    else if (vram == 0)       byGpu = QualityPreset::Medium;   // unknown: not enough to promise more
    else if (vram >= 10000)   byGpu = QualityPreset::Ultra;
    else if (vram >= 6000)    byGpu = QualityPreset::High;
    else if (vram >= 3000)    byGpu = QualityPreset::Medium;
    else                      byGpu = QualityPreset::Low;

    QualityPreset byHost;
    if      (ram >= 16000 && threads >= 8) byHost = QualityPreset::Ultra;
    else if (ram >= 12000 && threads >= 6) byHost = QualityPreset::High;
    else if (ram >= 8000  && threads >= 4) byHost = QualityPreset::Medium;
    else                                   byHost = QualityPreset::Low;

    return static_cast<QualityPreset>(std::min(static_cast<int>(byGpu), static_cast<int>(byHost)));
}

std::string recommendQualityReason(const HardwareInfo& hw)
{
    std::string out;
    char buf[96];
    if (!hw.gpu.valid()) out += "no graphics card reported, ";
    else if (hw.gpu.vramMB)
    {
        std::snprintf(buf, sizeof buf, "%llu MB video memory, ", static_cast<unsigned long long>(hw.gpu.vramMB));
        out += buf;
    }
    else out += "video memory unknown, ";
    std::snprintf(buf, sizeof buf, "%llu MB RAM, %d threads", static_cast<unsigned long long>(hw.ramTotalMB), hw.cpuThreads);
    out += buf;
    return out;
}

QualityPreset detectQualityPreset(const ProjectGraphics& g, const ProjectShadowSettings& shadows)
{
    for (int i = 0; i < 4; ++i)
    {
        const PresetRow& r = kPresetRows[i];
        if (g.antiAliasing == r.antiAliasing
            && nearlyEqual(g.renderScale, r.renderScale)
            && g.ssaoEnabled == r.ssaoEnabled
            && g.ssrEnabled == r.ssrEnabled
            && g.ssrQuality == r.ssrQuality
            && g.giEnabled == r.giEnabled
            && g.giShadowQuality == r.giShadowQuality
            && g.giReflectionsEnabled == r.giReflectionsEnabled
            && g.giReflQuality == r.giReflQuality
            && g.giReflBounces == r.giReflBounces
            && g.textureQuality == r.textureQuality
            && g.materialQuality == r.materialQuality
            && nearlyEqual(shadows.distance, r.shadowDistance)
            && shadows.cascadeCount == r.shadowCascades
            && shadows.resolution == r.shadowResolution
            && nearlyEqual(g.particleDensity, r.particleDensity))
            return static_cast<QualityPreset>(i);
    }
    return QualityPreset::Custom;
}

namespace
{
struct QualityField
{
    const char* name;
    float lo, hi;
    float (*get)(const ProjectGraphics&, const ProjectShadowSettings&);
    void  (*set)(ProjectGraphics&, ProjectShadowSettings&, float);   // already clamped
};

// A graphics member: range from the field list's own column, so the table
// cannot disagree with what ProjectSettings::clamp() enforces.
#define HE_QF_GFX(member, lo, hi) \
    { #member, static_cast<float>(lo), static_cast<float>(hi), \
      [](const ProjectGraphics& g, const ProjectShadowSettings&) { return static_cast<float>(g.member); }, \
      [](ProjectGraphics& g, ProjectShadowSettings&, float v) \
      { \
          if constexpr (std::is_same_v<decltype(g.member), bool>) g.member = v >= 0.5f; \
          else if constexpr (std::is_same_v<decltype(g.member), int>) g.member = static_cast<int>(std::lround(v)); \
          else g.member = v; \
      } }

const QualityField kQualityFields[] = {
    HE_QF_GFX(antiAliasing,          0.0, 4.0),
    HE_QF_GFX(renderScale,           0.25, 2.0),
    HE_QF_GFX(ssaoEnabled,           0.0, 1.0),
    HE_QF_GFX(ssrEnabled,            0.0, 1.0),
    HE_QF_GFX(ssrQuality,            0.0, 2.0),
    HE_QF_GFX(giEnabled,             0.0, 1.0),
    HE_QF_GFX(giShadowQuality,       0.0, 2.0),
    HE_QF_GFX(giReflectionsEnabled,  0.0, 1.0),
    HE_QF_GFX(giReflQuality,         0.0, 2.0),
    HE_QF_GFX(giReflBounces,         1.0, 4.0),
    HE_QF_GFX(textureQuality,        0.0, 2.0),
    HE_QF_GFX(materialQuality,       0.0, 2.0),
    HE_QF_GFX(bloomEnabled,          0.0, 1.0),
    HE_QF_GFX(dofEnabled,            0.0, 1.0),
    HE_QF_GFX(motionBlurEnabled,     0.0, 1.0),
    { "shadowDistance", 1.0f, ProjectShadowSettings::kMaxDistance,
      [](const ProjectGraphics&, const ProjectShadowSettings& s) { return s.distance; },
      [](ProjectGraphics&, ProjectShadowSettings& s, float v) { s.distance = v; } },
    { "shadowCascades", 1.0f, static_cast<float>(ProjectShadowSettings::kMaxCascades),
      [](const ProjectGraphics&, const ProjectShadowSettings& s) { return static_cast<float>(s.cascadeCount); },
      [](ProjectGraphics&, ProjectShadowSettings& s, float v) { s.cascadeCount = static_cast<int>(std::lround(v)); } },
    { "shadowResolution", static_cast<float>(ProjectShadowSettings::kMinResolution),
      static_cast<float>(ProjectShadowSettings::kMaxResolution),
      [](const ProjectGraphics&, const ProjectShadowSettings& s) { return static_cast<float>(s.resolution); },
      [](ProjectGraphics&, ProjectShadowSettings& s, float v)
      {
          int p = ProjectShadowSettings::kMinResolution;
          while (p < v && p < ProjectShadowSettings::kMaxResolution) p <<= 1;
          // The nearer power of two, not always the next one up.
          if (p > ProjectShadowSettings::kMinResolution && (p - v) > (v - p / 2)) p >>= 1;
          s.resolution = p;
      } },
    // Appended, so the public QualityField enum keeps its earlier numbers.
    HE_QF_GFX(particleDensity,       0.1, 1.0),
};
#undef HE_QF_GFX

const QualityField* findQualityField(const std::string& name)
{
    for (const QualityField& f : kQualityFields)
        if (name == f.name) return &f;
    return nullptr;
}
} // namespace

int qualityFieldCount() { return static_cast<int>(std::size(kQualityFields)); }

const char* qualityFieldName(int index)
{
    return (index >= 0 && index < qualityFieldCount()) ? kQualityFields[index].name : nullptr;
}

bool getQualityField(const ProjectGraphics& g, const ProjectShadowSettings& shadows,
                     const std::string& name, float& out)
{
    const QualityField* f = findQualityField(name);
    if (!f) return false;
    out = f->get(g, shadows);
    return true;
}

bool setQualityField(ProjectGraphics& g, ProjectShadowSettings& shadows,
                     const std::string& name, float value)
{
    const QualityField* f = findQualityField(name);
    if (!f || !std::isfinite(value)) return false;
    f->set(g, shadows, std::clamp(value, f->lo, f->hi));
    return true;
}

// ─── One level per area ───────────────────────────────────────────────────────
const char* qualitySettingName(QualitySetting s)
{
    switch (s)
    {
        case QualitySetting::Overall:              return "Overall";
        case QualitySetting::Shadows:              return "Shadows";
        case QualitySetting::AntiAliasing:         return "AntiAliasing";
        case QualitySetting::RenderResolution:     return "RenderResolution";
        case QualitySetting::AmbientOcclusion:     return "AmbientOcclusion";
        case QualitySetting::Reflections:          return "Reflections";
        case QualitySetting::GlobalIllumination:   return "GlobalIllumination";
        case QualitySetting::RayTracedReflections: return "RayTracedReflections";
        case QualitySetting::Textures:             return "Textures";
        case QualitySetting::Materials:            return "Materials";
        case QualitySetting::VFX:                  return "VFX";
    }
    return "Overall";
}

std::vector<std::string> qualityAreaFields(QualitySetting s)
{
    switch (s)
    {
        case QualitySetting::Overall:              return {};
        case QualitySetting::Shadows:              return { "shadowDistance", "shadowCascades", "shadowResolution" };
        case QualitySetting::AntiAliasing:         return { "antiAliasing" };
        case QualitySetting::RenderResolution:     return { "renderScale" };
        case QualitySetting::AmbientOcclusion:     return { "ssaoEnabled" };
        case QualitySetting::Reflections:          return { "ssrEnabled", "ssrQuality" };
        case QualitySetting::GlobalIllumination:   return { "giEnabled", "giShadowQuality" };
        case QualitySetting::RayTracedReflections: return { "giReflectionsEnabled", "giReflQuality", "giReflBounces" };
        case QualitySetting::Textures:             return { "textureQuality" };
        case QualitySetting::Materials:            return { "materialQuality" };
        case QualitySetting::VFX:                  return { "particleDensity" };
    }
    return {};
}

namespace
{
bool validArea(QualitySetting s) { return static_cast<int>(s) >= 0 && static_cast<int>(s) < kQualitySettingCount; }

// Do ALL of an area's fields equal this preset row's?
bool areaMatches(const PresetRow& r, QualitySetting a, const ProjectGraphics& g,
                 const ProjectShadowSettings& sh)
{
    switch (a)
    {
        case QualitySetting::Shadows:
            return nearlyEqual(sh.distance, r.shadowDistance) && sh.cascadeCount == r.shadowCascades
                && sh.resolution == r.shadowResolution;
        case QualitySetting::AntiAliasing:         return g.antiAliasing == r.antiAliasing;
        case QualitySetting::RenderResolution:     return nearlyEqual(g.renderScale, r.renderScale);
        case QualitySetting::AmbientOcclusion:     return g.ssaoEnabled == r.ssaoEnabled;
        case QualitySetting::Reflections:          return g.ssrEnabled == r.ssrEnabled && g.ssrQuality == r.ssrQuality;
        case QualitySetting::GlobalIllumination:   return g.giEnabled == r.giEnabled && g.giShadowQuality == r.giShadowQuality;
        case QualitySetting::RayTracedReflections: return g.giReflectionsEnabled == r.giReflectionsEnabled
                                                       && g.giReflQuality == r.giReflQuality
                                                       && g.giReflBounces == r.giReflBounces;
        case QualitySetting::Textures:             return g.textureQuality == r.textureQuality;
        case QualitySetting::Materials:            return g.materialQuality == r.materialQuality;
        case QualitySetting::VFX:                  return nearlyEqual(g.particleDensity, r.particleDensity);
        case QualitySetting::Overall:              break;
    }
    return false;
}
} // namespace

QualityLevel qualityLevelOf(QualitySetting s, const ProjectGraphics& g, const ProjectShadowSettings& sh)
{
    const QualityPreset overall = detectQualityPreset(g, sh);
    if (s == QualitySetting::Overall || !validArea(s)) return static_cast<QualityLevel>(overall);

    int lowest = -1;
    for (int i = 0; i < 4; ++i)
    {
        if (!areaMatches(kPresetRows[i], s, g, sh)) continue;
        // The whole configuration reads as this very preset: that row wins a tie.
        if (static_cast<int>(overall) == i) return static_cast<QualityLevel>(i);
        if (lowest < 0) lowest = i;
    }
    return lowest < 0 ? QualityLevel::Custom : static_cast<QualityLevel>(lowest);
}

bool setQualityLevelOf(QualitySetting s, QualityLevel level, ProjectGraphics& g, ProjectShadowSettings& sh)
{
    if (!validArea(s) || static_cast<int>(level) < 0 || static_cast<int>(level) >= kQualityPresetCount)
        return false;
    if (level == QualityLevel::Custom) return true;
    if (s == QualitySetting::Overall)
    {
        applyQualityPreset(static_cast<QualityPreset>(level), g, sh);
        return true;
    }
    const PresetRow& r = kPresetRows[static_cast<int>(level)];
    switch (s)
    {
        case QualitySetting::Shadows:
            sh.distance = r.shadowDistance; sh.cascadeCount = r.shadowCascades; sh.resolution = r.shadowResolution; break;
        case QualitySetting::AntiAliasing:         g.antiAliasing = r.antiAliasing; break;
        case QualitySetting::RenderResolution:     g.renderScale = r.renderScale; break;
        case QualitySetting::AmbientOcclusion:     g.ssaoEnabled = r.ssaoEnabled; break;
        case QualitySetting::Reflections:          g.ssrEnabled = r.ssrEnabled; g.ssrQuality = r.ssrQuality; break;
        case QualitySetting::GlobalIllumination:   g.giEnabled = r.giEnabled; g.giShadowQuality = r.giShadowQuality; break;
        case QualitySetting::RayTracedReflections:
            g.giReflectionsEnabled = r.giReflectionsEnabled; g.giReflQuality = r.giReflQuality;
            g.giReflBounces = r.giReflBounces; break;
        case QualitySetting::Textures:             g.textureQuality = r.textureQuality; break;
        case QualitySetting::Materials:            g.materialQuality = r.materialQuality; break;
        case QualitySetting::VFX:                  g.particleDensity = r.particleDensity; break;
        case QualitySetting::Overall:              break;
    }
    return true;
}

bool ProjectSettings::operator==(const ProjectSettings& o) const
{
    return game.title == o.game.title
        && game.splashEnabled == o.game.splashEnabled
        && game.splashImage == o.game.splashImage
        && game.splashSubtitle == o.game.splashSubtitle
        && game.cookStaticEntities == o.game.cookStaticEntities
        && game.localPlayers == o.game.localPlayers
        && game.fixedTimestep == o.game.fixedTimestep
        && game.maxFixedSteps == o.game.maxFixedSteps
        && nearlyEqual(shadows.distance, o.shadows.distance)
        && shadows.cascadeCount == o.shadows.cascadeCount
        && shadows.resolution == o.shadows.resolution
        && nearlyEqual(shadows.splitLambda, o.shadows.splitLambda)
        && nearlyEqual(shadows.slopeBias, o.shadows.slopeBias)
        && nearlyEqual(shadows.minBias, o.shadows.minBias)
        && physics.fixedHz == o.physics.fixedHz
        && physics.threads == o.physics.threads
        && nearlyEqual(physics.budgetMs, o.physics.budgetMs)
        && physics.eventsPerPoll == o.physics.eventsPerPoll
        && nearlyEqual(physics.gravity.x, o.physics.gravity.x)
        && nearlyEqual(physics.gravity.y, o.physics.gravity.y)
        && nearlyEqual(physics.gravity.z, o.physics.gravity.z)
        && nearlyEqual(physics.floatingOriginRadius, o.physics.floatingOriginRadius)
        && renderDefaults.useEditorSettings == o.renderDefaults.useEditorSettings
        && renderDefaults.windowWidth == o.renderDefaults.windowWidth
        && renderDefaults.windowHeight == o.renderDefaults.windowHeight
        && renderDefaults.windowMode == o.renderDefaults.windowMode
        && renderDefaults.vsync == o.renderDefaults.vsync
        && renderDefaults.backend == o.renderDefaults.backend
        && graphicsEqual(graphics, o.graphics)
        && autoQuality.enabled == o.autoQuality.enabled
        && nearlyEqual(autoQuality.targetFps, o.autoQuality.targetFps)
        && autoQuality.minLevel == o.autoQuality.minLevel
        && autoQuality.maxLevel == o.autoQuality.maxLevel
        && input.enabled == o.input.enabled
        && nearlyEqual(input.stickDeadzone, o.input.stickDeadzone)
        && nearlyEqual(input.triggerDeadzone, o.input.triggerDeadzone)
        && rvt.poolPages == o.rvt.poolPages
        && nearlyEqual(rvt.metersPerTexel, o.rvt.metersPerTexel)
        && nearlyEqual(rvt.nearRadiusM, o.rvt.nearRadiusM)
        && nearlyEqual(rvt.activationRadiusM, o.rvt.activationRadiusM)
        && rvt.maxPagesPerFrame == o.rvt.maxPagesPerFrame
        && rvt.nativeNear == o.rvt.nativeNear
        && rvt.tileNativeNear == o.rvt.tileNativeNear
        && antiCheat.enabled == o.antiCheat.enabled
        && antiCheat.integrityCheck == o.antiCheat.integrityCheck
        && nearlyEqual(antiCheat.tolerance, o.antiCheat.tolerance)
        && nearlyEqual(antiCheat.windowSec, o.antiCheat.windowSec)
        && antiCheat.maxInputsPerSecond == o.antiCheat.maxInputsPerSecond
        && nearlyEqual(antiCheat.scoreHalfLifeSec, o.antiCheat.scoreHalfLifeSec)
        && nearlyEqual(antiCheat.scoreSuspect, o.antiCheat.scoreSuspect)
        && nearlyEqual(antiCheat.scoreConfirmed, o.antiCheat.scoreConfirmed)
        && antiCheat.policySuspect == o.antiCheat.policySuspect
        && antiCheat.policyConfirmed == o.antiCheat.policyConfirmed
        && antiCheat.policyHard == o.antiCheat.policyHard
        && antiCheat.telemetryUrl == o.antiCheat.telemetryUrl
        && rulesEqual(antiCheat.rules, o.antiCheat.rules)
        && multiplayer.defaultPort == o.multiplayer.defaultPort
        && multiplayer.maxPlayers == o.multiplayer.maxPlayers
        && nearlyEqual(multiplayer.timeoutSec, o.multiplayer.timeoutSec)
        && nearlyEqual(multiplayer.tickHz, o.multiplayer.tickHz)
        && nearlyEqual(multiplayer.worldExtent, o.multiplayer.worldExtent)
        && nearlyEqual(multiplayer.interpolationDelaySec, o.multiplayer.interpolationDelaySec)
        && nearlyEqual(multiplayer.reconcileSnapDistance, o.multiplayer.reconcileSnapDistance)
        && nearlyEqual(multiplayer.reconcileSmoothing, o.multiplayer.reconcileSmoothing)
        && multiplayer.maxPendingInputs == o.multiplayer.maxPendingInputs
        && multiplayer.discoverLan == o.multiplayer.discoverLan
        && multiplayer.discoverDirectory == o.multiplayer.discoverDirectory
        && multiplayer.portMapping == o.multiplayer.portMapping
        && multiplayer.relayAddress == o.multiplayer.relayAddress
        && multiplayer.rpcPerSecond == o.multiplayer.rpcPerSecond
        && sourceControl.mode == o.sourceControl.mode
        && sourceControl.team == o.sourceControl.team
        && sourceControl.project == o.sourceControl.project;
}

void ProjectSettings::clamp()
{
    game.localPlayers = std::clamp(game.localPlayers, 1, ProjectGameSettings::kMaxLocalPlayers);
    // NaN fails both comparisons of std::clamp: the default, not a step that never ticks.
    if (!std::isfinite(game.fixedTimestep)) game.fixedTimestep = ProjectGameSettings{}.fixedTimestep;
    game.fixedTimestep = std::clamp(game.fixedTimestep, ProjectGameSettings::kMinFixedTimestep,
                                    ProjectGameSettings::kMaxFixedTimestep);
    game.maxFixedSteps = std::clamp(game.maxFixedSteps, 1, ProjectGameSettings::kMaxFixedSteps);
    auto& s = shadows;
    s.distance     = std::clamp(s.distance, 1.0f, ProjectShadowSettings::kMaxDistance);
    s.cascadeCount = std::clamp(s.cascadeCount, 1, ProjectShadowSettings::kMaxCascades);
    s.resolution   = roundToPowerOfTwo(std::clamp(s.resolution,
                                                  ProjectShadowSettings::kMinResolution,
                                                  ProjectShadowSettings::kMaxResolution));
    s.splitLambda  = std::clamp(s.splitLambda, 0.0f, 1.0f);
    s.slopeBias    = std::clamp(s.slopeBias, 0.0f, 0.1f);
    s.minBias      = std::clamp(s.minBias, 0.0f, 0.1f);

    auto& p = physics;
    p.fixedHz = std::clamp(p.fixedHz, ProjectPhysicsSettings::kMinHz, ProjectPhysicsSettings::kMaxHz);
    p.threads = std::clamp(p.threads, 0, ProjectPhysicsSettings::kMaxThreads);
    p.budgetMs = std::clamp(finiteOr(p.budgetMs, ProjectPhysicsSettings{}.budgetMs),
                            0.0f, ProjectPhysicsSettings::kMaxBudgetMs);
    p.eventsPerPoll = std::clamp(p.eventsPerPoll, 0, ProjectPhysicsSettings::kMaxEventsPerPoll);
    p.floatingOriginRadius = std::clamp(finiteOr(p.floatingOriginRadius, 0.0f),
                                        0.0f, ProjectPhysicsSettings::kMaxFloatingOriginRadius);
    for (int i = 0; i < 3; ++i)
    {
        if (!std::isfinite(p.gravity[i])) p.gravity[i] = 0.0f;
        p.gravity[i] = std::clamp(p.gravity[i], -1000.0f, 1000.0f);
    }

    auto& r = renderDefaults;
    r.windowWidth  = std::clamp(r.windowWidth,  ProjectRenderDefaults::kMinWindowEdge,
                                                ProjectRenderDefaults::kMaxWindowEdge);
    r.windowHeight = std::clamp(r.windowHeight, ProjectRenderDefaults::kMinWindowEdge,
                                                ProjectRenderDefaults::kMaxWindowEdge);
    if (std::find(std::begin(kWindowModes), std::end(kWindowModes), r.windowMode)
        == std::end(kWindowModes))
        r.windowMode = ProjectRenderDefaults{}.windowMode;

    {
        ProjectGraphics& g = graphics;
        const ProjectGraphics defaults;
#define HE_X(T, name, def, editorName, lo, hi) clampFieldFor(g.name, lo, hi, defaults.name);
        HE_PROJECT_GRAPHICS_FIELDS(HE_X)
#undef HE_X
        autoQuality.targetFps = std::clamp(finiteOr(autoQuality.targetFps, ProjectAutoQuality{}.targetFps),
                                           ProjectAutoQuality::kMinFps, ProjectAutoQuality::kMaxFps);
        autoQuality.minLevel  = std::clamp(autoQuality.minLevel, 0, 3);
        autoQuality.maxLevel  = std::clamp(autoQuality.maxLevel, autoQuality.minLevel, 3);
        // The tag is a label for the values (see QualityPreset): once they no
        // longer match its table — a hand edit, one slider moved — it is Custom.
        if (g.preset != QualityPreset::Custom && detectQualityPreset(g, shadows) != g.preset)
            g.preset = QualityPreset::Custom;
        input.stickDeadzone   = std::clamp(finiteOr(input.stickDeadzone, ProjectInputSettings{}.stickDeadzone),
                                           0.0f, ProjectInputSettings::kMaxDeadzone);
        input.triggerDeadzone = std::clamp(finiteOr(input.triggerDeadzone, ProjectInputSettings{}.triggerDeadzone),
                                           0.0f, ProjectInputSettings::kMaxDeadzone);
    }

    {
        using R = ProjectRvtSettings;
        rvt.poolPages         = std::clamp(rvt.poolPages, R::kMinPoolPages, R::kMaxPoolPages);
        rvt.metersPerTexel    = std::clamp(finiteOr(rvt.metersPerTexel, R{}.metersPerTexel), R::kMinTexel, R::kMaxTexel);
        rvt.nearRadiusM       = std::clamp(finiteOr(rvt.nearRadiusM, R{}.nearRadiusM), R::kMinRadius, R::kMaxRadius);
        rvt.activationRadiusM = std::clamp(finiteOr(rvt.activationRadiusM, R{}.activationRadiusM), R::kMinRadius, R::kMaxRadius);
        rvt.maxPagesPerFrame  = std::clamp(rvt.maxPagesPerFrame, R::kMinPagesPerFrame, R::kMaxPagesPerFrame);
    }

    using AC = ProjectAntiCheatSettings;
    auto& a = antiCheat;
    a.tolerance          = std::clamp(finiteOr(a.tolerance, AC{}.tolerance), 0.0f, AC::kMaxTolerance);
    a.windowSec          = std::clamp(finiteOr(a.windowSec, AC{}.windowSec),
                                      AC::kMinWindowSec, AC::kMaxWindowSec);
    a.maxInputsPerSecond = std::clamp(a.maxInputsPerSecond,
                                      AC::kMinInputsPerSecond, AC::kMaxInputsPerSecond);
    a.scoreHalfLifeSec   = std::clamp(finiteOr(a.scoreHalfLifeSec, AC{}.scoreHalfLifeSec),
                                      AC::kMinHalfLifeSec, AC::kMaxHalfLifeSec);
    a.scoreSuspect       = std::clamp(finiteOr(a.scoreSuspect, AC{}.scoreSuspect),
                                      0.0f, AC::kMaxScoreThreshold);
    // Confirmed below Suspect would make Suspect unreachable: the score would
    // jump straight past it. Confirmed is lifted, not Suspect lowered — the
    // one somebody edited last is the one that has to give way, and a raised
    // Suspect is the more common edit.
    a.scoreConfirmed     = std::clamp(finiteOr(a.scoreConfirmed, AC{}.scoreConfirmed),
                                      a.scoreSuspect, AC::kMaxScoreThreshold);
    // Log is not optional (§5.2): a level change is always a line in the log.
    a.policySuspect   = (a.policySuspect   & AC::AllResponses) | AC::Log;
    a.policyConfirmed = (a.policyConfirmed & AC::AllResponses) | AC::Log;
    a.policyHard      = (a.policyHard      & AC::AllResponses) | AC::Log;

    if (a.rules.size() > static_cast<std::size_t>(AC::kMaxRules))
        a.rules.resize(static_cast<std::size_t>(AC::kMaxRules));
    for (ProjectAntiCheatRule& rule : a.rules)
    {
        // An empty name is left alone: the page adds a row before it has a
        // name and saves the moment the first edit ends, so a clamp that
        // dropped nameless rules would delete the row under the user's cursor.
        // The runtime skips a rule it cannot address by name.
        rule.min          = std::clamp(finiteOr(rule.min, 0.0f), -AC::kMaxRuleValue, AC::kMaxRuleValue);
        rule.max          = std::clamp(finiteOr(rule.max, 0.0f), rule.min, AC::kMaxRuleValue);
        rule.maxPerSecond = std::clamp(finiteOr(rule.maxPerSecond, 0.0f), 0.0f, AC::kMaxRuleValue);
        rule.level        = kAntiCheatLevels[rule.levelIndex()];
    }

    using MP = ProjectMultiplayerSettings;
    auto& m = multiplayer;
    // 0 stays 0: "let the OS pick a port" is a real answer here, not a typo,
    // and it is the one the editor's second instance on this machine needs.
    m.defaultPort           = std::clamp(m.defaultPort, 0, MP::kMaxPort);
    m.maxPlayers            = std::clamp(m.maxPlayers, MP::kMinPlayers, MP::kMaxPlayers);
    m.timeoutSec            = std::clamp(finiteOr(m.timeoutSec, MP{}.timeoutSec),
                                         MP::kMinTimeoutSec, MP::kMaxTimeoutSec);
    m.tickHz                = std::clamp(finiteOr(m.tickHz, MP{}.tickHz),
                                         MP::kMinTickHz, MP::kMaxTickHz);
    m.worldExtent           = std::clamp(finiteOr(m.worldExtent, MP{}.worldExtent),
                                         MP::kMinWorldExtent, MP::kMaxWorldExtent);
    m.interpolationDelaySec = std::clamp(finiteOr(m.interpolationDelaySec, MP{}.interpolationDelaySec),
                                         0.0f, MP::kMaxInterpolationSec);
    m.reconcileSnapDistance = std::clamp(finiteOr(m.reconcileSnapDistance, MP{}.reconcileSnapDistance),
                                         0.0f, MP::kMaxSnapDistance);
    m.reconcileSmoothing    = std::clamp(finiteOr(m.reconcileSmoothing, MP{}.reconcileSmoothing),
                                         0.0f, MP::kMaxSmoothing);
    m.maxPendingInputs      = std::clamp(m.maxPendingInputs,
                                         MP::kMinPendingInputs, MP::kMaxPendingInputs);
    m.rpcPerSecond          = std::clamp(m.rpcPerSecond,
                                         MP::kMinRpcPerSecond, MP::kMaxRpcPerSecond);
}

void ProjectSettings::toJson(json& out) const
{
    out = json::object();
    out["version"] = kVersion;

    out["game"] = { { "title",          game.title },
                    { "splashEnabled",  game.splashEnabled },
                    { "splashImage",    game.splashImage },
                    { "splashSubtitle", game.splashSubtitle },
                    { "cookStaticEntities", game.cookStaticEntities },
                    { "localPlayers",   game.localPlayers },
                    { "fixedTimestep",  game.fixedTimestep },
                    { "maxFixedSteps",  game.maxFixedSteps } };

    out["shadows"] = {
        { "distance",     shadows.distance },
        { "cascadeCount", shadows.cascadeCount },
        { "resolution",   shadows.resolution },
        { "splitLambda",  shadows.splitLambda },
        { "slopeBias",    shadows.slopeBias },
        { "minBias",      shadows.minBias },
    };

    out["physics"] = {
        { "fixedHz", physics.fixedHz },
        { "gravity", { physics.gravity.x, physics.gravity.y, physics.gravity.z } },
        { "floatingOriginRadius", physics.floatingOriginRadius },
        { "threads", physics.threads },
        { "budgetMs", physics.budgetMs },
        { "eventsPerPoll", physics.eventsPerPoll },
    };

    {
        json g = json::object();
        g["enabled"] = graphics.enabled;
#define HE_X(T, name, def, editorName, lo, hi) g[#name] = graphics.name;
        HE_PROJECT_GRAPHICS_FIELDS(HE_X)
#undef HE_X
        g["qualityPreset"] = qualityPresetName(graphics.preset);
        out["graphics"] = std::move(g);
    }
    out["autoQuality"] = { { "enabled",   autoQuality.enabled },
                           { "targetFps", autoQuality.targetFps },
                           { "minLevel",  autoQuality.minLevel },
                           { "maxLevel",  autoQuality.maxLevel } };
    out["input"] = { { "enabled",         input.enabled },
                     { "stickDeadzone",   input.stickDeadzone },
                     { "triggerDeadzone", input.triggerDeadzone } };
    out["rvt"] = { { "poolPages",         rvt.poolPages },
                   { "metersPerTexel",    rvt.metersPerTexel },
                   { "nearRadiusM",       rvt.nearRadiusM },
                   { "activationRadiusM", rvt.activationRadiusM },
                   { "maxPagesPerFrame",  rvt.maxPagesPerFrame },
                   { "nativeNear",        rvt.nativeNear },
                   { "tileNativeNear",    rvt.tileNativeNear } };

    out["renderDefaults"] = {
        { "useEditorSettings", renderDefaults.useEditorSettings },
        { "windowWidth",       renderDefaults.windowWidth },
        { "windowHeight",      renderDefaults.windowHeight },
        { "windowMode",        renderDefaults.windowMode },
        { "vsync",             renderDefaults.vsync },
        { "backend",           renderDefaults.backend },
    };

    // The shape docs/anti-cheat-plan.md §4.4 shows, key for key.
    json rules = json::array();
    for (const ProjectAntiCheatRule& r : antiCheat.rules)
        rules.push_back({ { "name",         r.name },
                          { "min",          r.min },
                          { "max",          r.max },
                          { "maxPerSecond", r.maxPerSecond },
                          { "level",        r.level } });
    out["anticheat"] = {
        { "enabled",            antiCheat.enabled },
        { "integrityCheck",     antiCheat.integrityCheck },
        { "tolerance",          antiCheat.tolerance },
        { "windowSec",          antiCheat.windowSec },
        { "maxInputsPerSecond", antiCheat.maxInputsPerSecond },
        { "score", { { "halfLifeSec", antiCheat.scoreHalfLifeSec },
                     { "suspect",     antiCheat.scoreSuspect },
                     { "confirmed",   antiCheat.scoreConfirmed } } },
        { "policy", { { "suspect",   policyToJson(antiCheat.policySuspect) },
                      { "confirmed", policyToJson(antiCheat.policyConfirmed) },
                      { "hard",      policyToJson(antiCheat.policyHard) } } },
        { "telemetryUrl",       antiCheat.telemetryUrl },
        { "rules",              std::move(rules) },
    };

    // The shape docs/gameplay-replication-plan.md §8.4 shows, key for key.
    out["multiplayer"] = {
        { "defaultPort", multiplayer.defaultPort },
        { "maxPlayers",  multiplayer.maxPlayers },
        { "timeoutSec",  multiplayer.timeoutSec },
        { "tickHz",      multiplayer.tickHz },
        { "worldExtent", multiplayer.worldExtent },
        { "prediction", { { "interpolationDelaySec", multiplayer.interpolationDelaySec },
                          { "reconcileSnapDistance", multiplayer.reconcileSnapDistance },
                          { "reconcileSmoothing",    multiplayer.reconcileSmoothing },
                          { "maxPendingInputs",      multiplayer.maxPendingInputs } } },
        { "discovery", { { "lan",         multiplayer.discoverLan },
                         { "directory",   multiplayer.discoverDirectory },
                         { "portMapping", multiplayer.portMapping } } },
        { "rpcPerSecond", multiplayer.rpcPerSecond },
        // "" = direct. Not under "discovery": it decides how the session is
        // reached at all, not how it is found.
        { "relayAddress", multiplayer.relayAddress },
    };

    // The shape the team-server design §6.1 names.
    out["sourceControl"] = {
        { "mode",    sourceControl.teamServer() ? "teamServer" : "git" },
        { "team",    sourceControl.team },
        { "project", sourceControl.project },
    };
}

void ProjectSettings::fromJson(const json& in)
{
    *this = ProjectSettings{};
    if (!in.is_object()) return;

    {
        const json& g = section(in, "game");
        readString(g, "title",          game.title);
        readBool  (g, "splashEnabled",  game.splashEnabled);
        readString(g, "splashImage",    game.splashImage);
        readString(g, "splashSubtitle", game.splashSubtitle);
        readBool  (g, "cookStaticEntities", game.cookStaticEntities);
        readNumber(g, "localPlayers",   game.localPlayers);
        readNumber(g, "fixedTimestep",  game.fixedTimestep);
        readNumber(g, "maxFixedSteps",  game.maxFixedSteps);
    }
    {
        const json& s = section(in, "shadows");
        readNumber(s, "distance",     shadows.distance);
        readNumber(s, "cascadeCount", shadows.cascadeCount);
        readNumber(s, "resolution",   shadows.resolution);
        readNumber(s, "splitLambda",  shadows.splitLambda);
        readNumber(s, "slopeBias",    shadows.slopeBias);
        readNumber(s, "minBias",      shadows.minBias);
    }
    {
        const json& p = section(in, "physics");
        readNumber(p, "fixedHz", physics.fixedHz);
        readNumber(p, "floatingOriginRadius", physics.floatingOriginRadius);
        readNumber(p, "threads", physics.threads);
        readNumber(p, "budgetMs", physics.budgetMs);
        readNumber(p, "eventsPerPoll", physics.eventsPerPoll);
        const auto g = p.find("gravity");
        if (g != p.end() && g->is_array() && g->size() == 3)
        {
            glm::vec3 v = physics.gravity;
            bool ok = true;
            for (int i = 0; i < 3 && ok; ++i)
            {
                if (!(*g)[i].is_number()) { ok = false; break; }
                v[i] = (*g)[i].get<float>();
            }
            if (ok) physics.gravity = v;
        }
    }
    {
        const json& r = section(in, "renderDefaults");
        readBool  (r, "useEditorSettings", renderDefaults.useEditorSettings);
        readNumber(r, "windowWidth",       renderDefaults.windowWidth);
        readNumber(r, "windowHeight",      renderDefaults.windowHeight);
        readString(r, "windowMode",        renderDefaults.windowMode);
        readBool  (r, "vsync",             renderDefaults.vsync);
        readString(r, "backend",           renderDefaults.backend);
    }
    {
        const json& g = section(in, "graphics");
        readBool(g, "enabled", graphics.enabled);
#define HE_X(T, name, def, editorName, lo, hi) readField(g, #name, graphics.name);
        HE_PROJECT_GRAPHICS_FIELDS(HE_X)
#undef HE_X
        // A missing or unknown name stays Custom — the tag a file written before
        // presets existed implicitly carries.
        std::string presetName;
        readString(g, "qualityPreset", presetName);
        qualityPresetFromName(presetName, graphics.preset);
        // A file from before the VFX area: its preset's particle density, so a
        // project saved as Low still reads Low rather than Custom.
        if (!g.contains("particleDensity") && graphics.preset != QualityPreset::Custom)
            graphics.particleDensity = kPresetRows[static_cast<int>(graphics.preset)].particleDensity;
        const json& aq = section(in, "autoQuality");
        readBool  (aq, "enabled",   autoQuality.enabled);
        readNumber(aq, "targetFps", autoQuality.targetFps);
        readNumber(aq, "minLevel",  autoQuality.minLevel);
        readNumber(aq, "maxLevel",  autoQuality.maxLevel);
        const json& i = section(in, "input");
        readBool  (i, "enabled",         input.enabled);
        readNumber(i, "stickDeadzone",   input.stickDeadzone);
        readNumber(i, "triggerDeadzone", input.triggerDeadzone);
    }
    {
        // "enabled" (before RVT 2.0, Thema 335) is read past: on/off is the global switch (Preferences > Rendering).
        const json& r = section(in, "rvt");
        readNumber(r, "poolPages",         rvt.poolPages);
        readNumber(r, "metersPerTexel",    rvt.metersPerTexel);
        readNumber(r, "nearRadiusM",       rvt.nearRadiusM);
        readNumber(r, "activationRadiusM", rvt.activationRadiusM);
        readNumber(r, "maxPagesPerFrame",  rvt.maxPagesPerFrame);
        readBool  (r, "nativeNear",        rvt.nativeNear);   // missing (a file from before) = the default, on
        readBool  (r, "tileNativeNear",    rvt.tileNativeNear);   // missing = the default, off
    }
    {
        const json& a = section(in, "anticheat");
        readBool  (a, "enabled",            antiCheat.enabled);
        readBool  (a, "integrityCheck",     antiCheat.integrityCheck);
        readNumber(a, "tolerance",          antiCheat.tolerance);
        readNumber(a, "windowSec",          antiCheat.windowSec);
        readNumber(a, "maxInputsPerSecond", antiCheat.maxInputsPerSecond);
        const json& sc = section(a, "score");
        readNumber(sc, "halfLifeSec", antiCheat.scoreHalfLifeSec);
        readNumber(sc, "suspect",     antiCheat.scoreSuspect);
        readNumber(sc, "confirmed",   antiCheat.scoreConfirmed);
        const json& po = section(a, "policy");
        readPolicy(po, "suspect",   antiCheat.policySuspect);
        readPolicy(po, "confirmed", antiCheat.policyConfirmed);
        readPolicy(po, "hard",      antiCheat.policyHard);
        readString(a, "telemetryUrl", antiCheat.telemetryUrl);
        // A rules key that is there and an array is taken whole — an empty one
        // is "no rules", not "the default's rules" (which is also none). An
        // element that is not an object is skipped, not turned into a blank
        // rule; a rule with a missing field gets that field's default.
        const auto rules = a.find("rules");
        if (rules != a.end() && rules->is_array())
        {
            antiCheat.rules.clear();
            for (const json& e : *rules)
            {
                if (!e.is_object()) continue;
                ProjectAntiCheatRule rule;
                readString(e, "name",         rule.name);
                readNumber(e, "min",          rule.min);
                readNumber(e, "max",          rule.max);
                readNumber(e, "maxPerSecond", rule.maxPerSecond);
                readString(e, "level",        rule.level);
                antiCheat.rules.push_back(std::move(rule));
            }
        }
    }
    {
        const json& m = section(in, "multiplayer");
        readNumber(m, "defaultPort", multiplayer.defaultPort);
        readNumber(m, "maxPlayers",  multiplayer.maxPlayers);
        readNumber(m, "timeoutSec",  multiplayer.timeoutSec);
        readNumber(m, "tickHz",      multiplayer.tickHz);
        readNumber(m, "worldExtent", multiplayer.worldExtent);
        const json& pr = section(m, "prediction");
        readNumber(pr, "interpolationDelaySec", multiplayer.interpolationDelaySec);
        readNumber(pr, "reconcileSnapDistance", multiplayer.reconcileSnapDistance);
        readNumber(pr, "reconcileSmoothing",    multiplayer.reconcileSmoothing);
        readNumber(pr, "maxPendingInputs",      multiplayer.maxPendingInputs);
        const json& di = section(m, "discovery");
        readBool(di, "lan",         multiplayer.discoverLan);
        readBool(di, "directory",   multiplayer.discoverDirectory);
        readBool(di, "portMapping", multiplayer.portMapping);
        readNumber(m, "rpcPerSecond", multiplayer.rpcPerSecond);
        readString(m, "relayAddress", multiplayer.relayAddress);
    }
    {
        const json& sc = section(in, "sourceControl");
        // An unknown mode is "git": a newer editor's mode this one does not know
        // must not switch direct source control off.
        std::string mode;
        readString(sc, "mode", mode);
        sourceControl.mode = mode == "teamServer" ? ProjectSourceControlSettings::Mode::TeamServer
                                                  : ProjectSourceControlSettings::Mode::Git;
        readString(sc, "team",    sourceControl.team);
        readString(sc, "project", sourceControl.project);
    }

    clamp();
}

// ─── The file ─────────────────────────────────────────────────────────────────

std::filesystem::path projectSettingsPath(const std::filesystem::path& projectRoot)
{
    return projectRoot / "Config" / "ProjectSettings.json";
}

bool loadProjectSettings(const std::filesystem::path& projectRoot, ProjectSettings& out)
{
    const std::filesystem::path path = projectSettingsPath(projectRoot);
    std::error_code ec;
    if (!std::filesystem::exists(path, ec))
    {
        out = ProjectSettings{};
        return true;
    }

    std::ifstream in(path);
    if (!in.is_open())
    {
        HE_LOG_ERROR(Config, "Project settings: '%s' exists but cannot be read",
                     path.string().c_str());
        return false;
    }
    const json j = json::parse(in, nullptr, /*allow_exceptions=*/false);
    if (j.is_discarded() || !j.is_object())
    {
        HE_LOG_ERROR(Config, "Project settings: '%s' is not a JSON object — left untouched",
                     path.string().c_str());
        return false;
    }
    out.fromJson(j);
    return true;
}

bool saveProjectSettings(const std::filesystem::path& projectRoot, const ProjectSettings& settings)
{
    const std::filesystem::path path = projectSettingsPath(projectRoot);
    std::error_code ec;
    const bool exists = std::filesystem::exists(path, ec);
    if (!exists && settings.isDefault())
        return true;   // nothing to say, and no file to say it in

    std::filesystem::create_directories(path.parent_path(), ec);

    json j;
    settings.toJson(j);

    // Temp + rename, as the .heproj does: an in-place truncate would leave an
    // empty file behind a crash mid-write, and this one is read at every open.
    const std::filesystem::path tmp = path.string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out.is_open())
        {
            HE_LOG_ERROR(Config, "Project settings: cannot create '%s'", tmp.string().c_str());
            return false;
        }
        out << j.dump(4, ' ', false, json::error_handler_t::replace) << '\n';
        out.flush();
        if (!out.good())
        {
            out.close();
            std::filesystem::remove(tmp, ec);
            HE_LOG_ERROR(Config, "Project settings: write to '%s' failed — the previous file is intact",
                         tmp.string().c_str());
            return false;
        }
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec)
    {
        std::error_code ec2;
        std::filesystem::remove(tmp, ec2);
        HE_LOG_ERROR(Config, "Project settings: could not replace '%s' (%s)",
                     path.string().c_str(), ec.message().c_str());
        return false;
    }
    return true;
}

} // namespace HE
