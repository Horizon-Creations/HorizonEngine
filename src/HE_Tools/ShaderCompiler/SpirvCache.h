#pragma once
// ─── GLSL → SPIR-V, remembered on disk ───────────────────────────────────────
// glslang takes 20 to 40 ms for one material's fragment, and a package carries no G-buffer
// variant of a material: a game with a hundred materials spent seconds of every start on
// the same text (docs/game-loading-screen-2026-12-24.md). So the SPIR-V is kept in the
// user's folder, beside the pipeline cache (which only sits behind it).
//
// The rules are D3DShaderCache.h's: the key is everything the output depends on (the text,
// the stage, glslang's version and kMagic, to be raised when glslToSpirv's options change),
// and a file is used only when its header repeats the request and the payload has the
// stated size and hash. Anything else is a miss and compiles.
#include "ShaderCompiler.h"

#include <Hpak/HpakFormat.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace he::shaderc::spirvcache
{
namespace fs = std::filesystem;

inline constexpr char   kMagic[8] = { 'H', 'E', 'S', 'P', 'I', 'R', 'V', '1' };
inline constexpr size_t kMaxFiles = 1024;   // 20 to 200 KB each

struct Header
{
    char     magic[8];
    uint64_t textHash, textSize;
    uint64_t compiler;       // glslang's version
    uint64_t stage;
    uint64_t words, wordsHash;
};

inline uint64_t hashOf(const void* data, size_t size)
{
    return Hpak::hash64(static_cast<const uint8_t*>(data), size);
}

inline Header headerFor(const std::string& glsl, Stage stage, uint64_t compiler)
{
    Header h{};
    std::memcpy(h.magic, kMagic, sizeof(kMagic));
    h.textHash = hashOf(glsl.data(), glsl.size());
    h.textSize = glsl.size();
    h.compiler = compiler;
    h.stage    = static_cast<uint64_t>(stage);
    return h;   // words and wordsHash are the answer's
}

inline fs::path fileFor(const fs::path& dir, const Header& request)
{
    char name[32];
    std::snprintf(name, sizeof(name), "%016llx.spv",
                  static_cast<unsigned long long>(hashOf(&request, offsetof(Header, words))));
    return dir / name;
}

inline bool load(const fs::path& dir, const Header& request, std::vector<uint32_t>& out)
{
    const fs::path file = fileFor(dir, request);
    std::ifstream in(file, std::ios::binary);
    Header got{};
    if (!in || !in.read(reinterpret_cast<char*>(&got), sizeof(got))) return false;
    if (std::memcmp(&got, &request, offsetof(Header, words)) != 0) return false;
    if (got.words < 5 || got.words > (16u << 20)) return false;
    std::vector<uint32_t> words(static_cast<size_t>(got.words));
    const size_t bytes = words.size() * sizeof(uint32_t);
    if (!in.read(reinterpret_cast<char*>(words.data()), static_cast<std::streamsize>(bytes))) return false;
    if (in.peek() != std::char_traits<char>::eof()) return false;   // longer than stated
    if (hashOf(words.data(), bytes) != got.wordsHash) return false;
    out = std::move(words);
    in.close();
    std::error_code ec;
    fs::last_write_time(file, fs::file_time_type::clock::now(), ec);   // for prune
    return true;
}

// Written beside it and renamed over: two games share the folder, and nobody reads half a file.
inline void store(const fs::path& dir, Header h, const std::vector<uint32_t>& words)
{
    static const uint32_t        process = std::random_device{}();
    static std::atomic<uint32_t> seq{ 0 };
    const size_t bytes = words.size() * sizeof(uint32_t);
    h.words     = words.size();
    h.wordsHash = hashOf(words.data(), bytes);
    std::error_code ec;
    fs::create_directories(dir, ec);
    const fs::path file = fileFor(dir, h);
    fs::path tmp = file;
    tmp += "." + std::to_string(process) + "." + std::to_string(seq++) + ".tmp";
    bool ok = false;
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(&h), sizeof(h));
        out.write(reinterpret_cast<const char*>(words.data()), static_cast<std::streamsize>(bytes));
        ok = out.flush().good();
    }
    if (ok) fs::rename(tmp, file, ec);
    if (!ok || ec) fs::remove(tmp, ec);
}

// Past kMaxFiles the least recently used quarter goes.
inline void prune(const fs::path& dir, size_t maxFiles = kMaxFiles)
{
    std::error_code ec;
    std::vector<std::pair<fs::file_time_type, fs::path>> files;
    for (const auto& e : fs::directory_iterator(dir, ec))
        if (e.is_regular_file(ec)) files.emplace_back(e.last_write_time(ec), e.path());
    if (files.size() <= maxFiles) return;
    std::sort(files.begin(), files.end());
    const size_t drop = files.size() - maxFiles * 3 / 4;
    for (size_t i = 0; i < drop; ++i) fs::remove(files[i].second, ec);
}
} // namespace he::shaderc::spirvcache
