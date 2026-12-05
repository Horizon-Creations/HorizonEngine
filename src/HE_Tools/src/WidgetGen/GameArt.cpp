#include "GameArt.h"

#include <ContentManager/Assets.h>
#include <ContentManager/ContentManager.h>
#include <Types/UUID.h>

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>

namespace
{
// widget_gen's block is 0x200 + component index; the art sits well above any
// index the library will reach. Appended, never reordered, like the components.
constexpr uint64_t kArtBaseHi = 0x0000000000000280ULL;

using glm::vec3;
using glm::vec4;

// The picture top-down, straight alpha. Turned bottom-up on save: that is how a
// texture asset stores its rows (see uiQuad's comment in UIElement.cpp).
struct Img
{
    int w, h;
    std::vector<vec4> px;
    Img(int w_, int h_) : w(w_), h(h_), px(static_cast<size_t>(w_ * h_), vec4(0.0f)) {}
    vec4& at(int x, int y) { return px[static_cast<size_t>(y * w + x)]; }
};

// Deterministic noise: the files must come out byte-identical on every run.
float hash(int x, int y)
{
    uint32_t n = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(y) * 668265263u;
    n = (n ^ (n >> 13)) * 1274126177u;
    return static_cast<float>((n ^ (n >> 16)) & 0xFFFFu) / 65535.0f;
}
float valueNoise(float x, float y)
{
    const int xi = static_cast<int>(std::floor(x)), yi = static_cast<int>(std::floor(y));
    float fx = x - static_cast<float>(xi), fy = y - static_cast<float>(yi);
    fx = fx * fx * (3.0f - 2.0f * fx); fy = fy * fy * (3.0f - 2.0f * fy);
    return glm::mix(glm::mix(hash(xi, yi), hash(xi + 1, yi), fx),
                    glm::mix(hash(xi, yi + 1), hash(xi + 1, yi + 1), fx), fy);
}
float fbm(float x, float y)
{
    return valueNoise(x, y) * 0.5f + valueNoise(x * 2.0f, y * 2.0f) * 0.3f + valueNoise(x * 4.0f, y * 4.0f) * 0.2f;
}

// Distance into a rounded box from its edge: positive inside.
float inset(const Img& i, int x, int y, float radius)
{
    const float hx = i.w * 0.5f, hy = i.h * 0.5f;
    const float qx = std::abs(x + 0.5f - hx) - (hx - radius), qy = std::abs(y + 0.5f - hy) - (hy - radius);
    return radius - glm::length(glm::vec2(std::max(qx, 0.0f), std::max(qy, 0.0f))) - std::min(std::max(qx, qy), 0.0f);
}

const vec3 kBronze(0.66f, 0.50f, 0.22f), kBronzeDark(0.30f, 0.20f, 0.08f), kLine(0.09f, 0.055f, 0.03f);

// A bronze rim `width` thick from the edge, lit from the top left, between two
// dark lines. Returns false where the pixel is inside the rim's hole.
bool rim(const Img& i, int x, int y, float d, float width, vec3& out)
{
    if (d >= width) return false;
    if (d < 1.0f || d >= width - 1.0f) { out = kLine; return true; }
    const float lit = glm::clamp(1.0f - (static_cast<float>(x) / i.w + static_cast<float>(y) / i.h) * 0.5f, 0.0f, 1.0f);
    out = glm::mix(kBronzeDark, kBronze, 0.35f + 0.65f * lit) * (0.92f + 0.16f * hash(x, y));
    return true;
}

// A sheet of parchment: mottled, browned toward a ragged edge.
Img parchment()
{
    Img i(128, 128);
    for (int y = 0; y < i.h; ++y)
        for (int x = 0; x < i.w; ++x)
        {
            const float edge = static_cast<float>(std::min(std::min(x, y), std::min(i.w - 1 - x, i.h - 1 - y)));
            const float d = edge - fbm(x * 0.11f, y * 0.11f) * 5.0f;      // the ragged outline
            const float a = glm::smoothstep(0.0f, 1.6f, d);
            vec3 c = vec3(0.87f, 0.77f, 0.57f) * (0.86f + 0.24f * fbm(x * 0.045f, y * 0.045f));
            c *= 0.97f + 0.06f * hash(x, y);                              // fibre
            c = glm::mix(c, vec3(0.43f, 0.28f, 0.13f), 0.75f * std::exp(-std::max(d, 0.0f) / 8.0f));
            c = glm::mix(vec3(0.20f, 0.12f, 0.05f), c, glm::smoothstep(0.0f, 2.5f, d));
            i.at(x, y) = vec4(c, a);
        }
    return i;
}

// A wooden plaque in a bronze rim: the button.
Img plaque()
{
    Img i(96, 48);
    for (int y = 0; y < i.h; ++y)
        for (int x = 0; x < i.w; ++x)
        {
            const float d = inset(i, x, y, 6.0f);
            vec3 c;
            if (!rim(i, x, y, d, 4.0f, c))
            {
                const float grain = fbm(x * 0.05f, y * 0.9f);
                c = vec3(0.33f, 0.20f, 0.10f) * (0.78f + 0.40f * grain);
                c *= 1.0f - 0.25f * glm::smoothstep(0.35f, 1.0f, static_cast<float>(y) / i.h);   // heavier below
                c *= 1.0f + 0.30f * std::exp(-(d - 4.0f) / 2.0f) * (y < i.h / 2 ? 1.0f : -1.0f); // bevel
            }
            i.at(x, y) = vec4(c, glm::clamp(d + 0.5f, 0.0f, 1.0f));
        }
    return i;
}

// A hollow bronze frame, for a bar to sit in.
Img frame()
{
    Img i(48, 24);
    for (int y = 0; y < i.h; ++y)
        for (int x = 0; x < i.w; ++x)
        {
            const float d = inset(i, x, y, 4.0f);
            vec3 c(0.0f);
            const bool on = rim(i, x, y, d, 4.0f, c);
            // The shadow the rim throws onto what it frames.
            const float shade = on ? 1.0f : 0.45f * std::exp(-(d - 4.0f) / 1.5f);
            i.at(x, y) = vec4(c, glm::clamp(d + 0.5f, 0.0f, 1.0f) * shade);
        }
    return i;
}

// A recessed square in a bronze rim: one place in a pack.
Img slot()
{
    Img i(64, 64);
    for (int y = 0; y < i.h; ++y)
        for (int x = 0; x < i.w; ++x)
        {
            const float d = inset(i, x, y, 6.0f);
            vec3 c;
            if (!rim(i, x, y, d, 4.0f, c))
            {
                c = vec3(0.17f, 0.115f, 0.07f) * (0.85f + 0.3f * fbm(x * 0.2f, y * 0.2f));
                // Sunk: dark under the top and left rim, a little light at the bottom right.
                const float top = std::exp(-static_cast<float>(std::min(x, y) - 4) / 5.0f);
                const float low = std::exp(-static_cast<float>(std::min(i.w - 1 - x, i.h - 1 - y) - 4) / 3.0f);
                c = c * (1.0f - 0.55f * top) + vec3(0.10f, 0.07f, 0.03f) * low;
            }
            i.at(x, y) = vec4(c, glm::clamp(d + 0.5f, 0.0f, 1.0f));
        }
    return i;
}

// An inked rule with a lozenge in its middle, fading out at both ends.
Img divider()
{
    Img i(160, 12);
    const vec3 ink(0.36f, 0.22f, 0.09f);
    for (int y = 0; y < i.h; ++y)
        for (int x = 0; x < i.w; ++x)
        {
            const float cx = x + 0.5f - i.w * 0.5f, cy = y + 0.5f - i.h * 0.5f;
            const float fade = 1.0f - glm::smoothstep(0.55f, 1.0f, std::abs(cx) / (i.w * 0.5f));
            const float line = (1.0f - glm::smoothstep(0.6f, 1.4f, std::abs(cy))) * fade;
            const float lozenge = 1.0f - glm::smoothstep(4.5f, 5.5f, std::abs(cx) * 0.6f + std::abs(cy));
            i.at(x, y) = vec4(ink, std::max(line, lozenge));
        }
    return i;
}

bool saveTexture(ContentManager& cm, const char* name, const Img& i, uint64_t index)
{
    TextureAsset a;
    a.type = HE::AssetType::Texture;
    a.name = name;
    a.path = std::string(name) + ".hasset";
    a.id   = HE::UUID{ kArtBaseHi + index, 0x0000000000000001ULL };
    a.width = static_cast<uint32_t>(i.w); a.height = static_cast<uint32_t>(i.h);
    a.channels = 4; a.mipLevels = 1;
    a.format = TextureFormat::RGBA8;
    a.srgb = true;
    a.data.resize(static_cast<size_t>(i.w * i.h * 4));
    for (int y = 0; y < i.h; ++y)
        for (int x = 0; x < i.w; ++x)
        {
            const vec4 c = glm::clamp(i.px[static_cast<size_t>((i.h - 1 - y) * i.w + x)], 0.0f, 1.0f);
            uint8_t* o = &a.data[static_cast<size_t>((y * i.w + x) * 4)];
            for (int k = 0; k < 4; ++k) o[k] = static_cast<uint8_t>(c[k] * 255.0f + 0.5f);
        }
    const bool ok = cm.saveAsset(a);
    std::printf("  art %-16s %dx%d%s\n", name, i.w, i.h, ok ? "" : "  FAILED");
    return ok;
}

bool saveFont(ContentManager& cm, const char* name, const std::filesystem::path& ttf, uint64_t index)
{
    std::ifstream in(ttf, std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (bytes.empty())
    {
        std::fprintf(stderr, "  art %s: cannot read %s\n", name, ttf.string().c_str());
        return false;
    }
    FontAsset a;
    a.type = HE::AssetType::Font;
    a.name = name;
    a.path = std::string(name) + ".hasset";
    a.id   = HE::UUID{ kArtBaseHi + index, 0x0000000000000001ULL };
    a.fontData = std::move(bytes);
    a.size = 48;   // FontImporter's default bake size
    const bool ok = cm.saveAsset(a);
    std::printf("  art %-16s font%s\n", name, ok ? "" : "  FAILED");
    return ok;
}
}

bool GameArt::write(const std::filesystem::path& engineContent, const std::filesystem::path& fontsDir)
{
    const std::filesystem::path dir = engineContent / "UI" / "Medieval";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    ContentManager cm(dir.string());
    bool ok = true;
    ok &= saveTexture(cm, "Parchment", parchment(), 0);
    ok &= saveTexture(cm, "Plaque",    plaque(),    1);
    ok &= saveTexture(cm, "Frame",     frame(),     2);
    ok &= saveTexture(cm, "Slot",      slot(),      3);
    ok &= saveTexture(cm, "Divider",   divider(),   4);
    ok &= saveFont(cm, "IMFellEnglish",   fontsDir / "IMFellEnglish-Regular.ttf",   5);
    ok &= saveFont(cm, "IMFellEnglishSC", fontsDir / "IMFellEnglishSC-Regular.ttf", 6);

    // The font shelf (Engine/Fonts): faces of different character to pick from
    // without importing anything. All free to ship (OFL; Special Elite Apache
    // 2.0), licence texts beside the .ttf files in EditorDeps/Fonts. A variable
    // font is baked at its default weight. Indices are appended, never reused.
    const std::filesystem::path shelf = engineContent / "Fonts";
    std::filesystem::create_directories(shelf, ec);
    ContentManager fonts(shelf.string());
    static constexpr const char* kShelf[] = {
        "Cinzel", "MedievalSharp", "PirataOne",                    // fantasy
        "Orbitron", "ShareTechMono", "Rajdhani",                   // science fiction, HUD
        "PressStart2P", "Bangers", "Creepster", "SpecialElite",    // pixel, comic, horror, typewriter
        "Inter", "Lora", "JetBrainsMono",                          // plain reading faces: sans, serif, mono
    };
    uint64_t index = 16;
    for (const char* name : kShelf)
        ok &= saveFont(fonts, name, fontsDir / (std::string(name) + ".ttf"), index++);
    return ok;
}
