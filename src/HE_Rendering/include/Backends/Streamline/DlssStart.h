#pragma once
// ─────────────────────────────────────────────────────────────────────────────
// How NVIDIA Streamline is started (docs/dlss-start-2026-12-24.md). Its start takes 3 to 5 s (slInit, then the device
// call), all of it in NVIDIA's code. So it is done once in NVIDIA's order while everything waits (Plan::Ask), and what came
// out is remembered: the extensions, features and queues the device must carry, and what the menus answer. Every later
// start with the same driver, GPU and Streamline makes the device from the remembered lists and starts Streamline on a
// thread of its own while the game already draws (Plan::Late); the renderer takes it over at the start of a frame.
//
// The remembered answer is one small JSON file per API and GPU beside the pipeline caches. It is used only when its hash
// is right and it names exactly this driver, GPU and Streamline; anything else is a miss, and Streamline is asked again.
//
// Nothing of Vulkan, D3D or Streamline here: tests/test_dlss_start.cpp drives all of it without the card.
// ─────────────────────────────────────────────────────────────────────────────
#include <Hpak/HpakFormat.h>
#include <Platform/BuildProfile.h>

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace HE::dlssstart
{
// Everything the remembered answer depends on.
struct Key
{
    std::string api;               // "vulkan", "d3d12"
    uint32_t    vendor = 0, device = 0;
    std::string driver;
    std::string streamline;        // SDK version
    bool        frameGen = false;  // DLSS-G, Reflex and PC Latency loaded beside DLSS (HE_DLSS_FG)
    bool operator==(const Key&) const = default;
};

// What a Vulkan device must carry (empty on D3D).
struct Needs
{
    std::vector<std::string> instance, device, features12, features13;
    uint32_t graphicsQueues = 0, computeQueues = 0;
    bool operator==(const Needs&) const = default;
};

struct Memo
{
    Key   key;
    Needs dlss, all;               // DLSS alone; with frame generation, Reflex and PC Latency
    // What the renderer's Capabilities say until Streamline has answered again.
    bool  supported = false;
    int   frameGenMax = 1;
    bool  frameGenDynamic = false, reflex = false;
    // Late starts that never came back (counted up before one, 0 again after it). At kGiveUp this machine is asked in
    // NVIDIA's order from then on: the late start is outside what NVIDIA documents for Vulkan, so a driver may not take it.
    int   unfinished = 0;
    // DLSS Frame Generation ran in the last session: the next one keeps NVIDIA's order. Whether it generates frames after a
    // late start is not proven (it only does so for the window in front), and its players wait as long as they always did.
    bool  frameGenUsed = false;
    bool operator==(const Memo&) const = default;
};
inline constexpr int kGiveUp = 2;

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Key, api, vendor, device, driver, streamline, frameGen)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Needs, instance, device, features12, features13, graphicsQueues, computeQueues)
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE(Memo, key, dlss, all, supported, frameGenMax, frameGenDynamic, reflex, unfinished, frameGenUsed)

inline std::string toText(const Memo& m)
{
    const std::string body = nlohmann::json(m).dump();
    return nlohmann::json{ { "hash", Hpak::hash64(reinterpret_cast<const uint8_t*>(body.data()), body.size()) }, { "memo", nlohmann::json(m) } }.dump(1);
}

// False (and `out` untouched) for anything but an intact answer to exactly this key.
inline bool fromText(const std::string& text, const Key& key, Memo& out)
{
    const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    if (!j.is_object() || !j.contains("hash") || !j.contains("memo")) return false;
    try
    {
        const std::string body = j.at("memo").dump();
        if (j.at("hash").get<uint64_t>() != Hpak::hash64(reinterpret_cast<const uint8_t*>(body.data()), body.size())) return false;
        Memo m = j.at("memo").get<Memo>();
        if (!(m.key == key)) return false;
        out = std::move(m);
        return true;
    }
    catch (const nlohmann::json::exception&)
    {
        return false;   // an older or newer form of the file
    }
}

inline std::filesystem::path fileFor(const std::filesystem::path& dir, const Key& key)
{
    char name[64];
    std::snprintf(name, sizeof(name), "%s_%04x_%04x.json", key.api.c_str(), key.vendor, key.device);
    return dir / name;
}

inline bool load(const std::filesystem::path& file, const Key& key, Memo& out)
{
    std::ifstream in(file, std::ios::binary);
    if (!in) return false;
    return fromText(std::string(std::istreambuf_iterator<char>(in), {}), key, out);
}

// Written beside it and renamed over: a second game reading it at that moment never sees half a file.
inline bool save(const std::filesystem::path& file, const Memo& m)
{
    std::error_code ec;
    std::filesystem::create_directories(file.parent_path(), ec);
    std::filesystem::path tmp = file;
    tmp += ".tmp" + std::to_string(std::hash<std::thread::id>{}(std::this_thread::get_id()));
    bool ok = false;
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        ok = out && (out << toText(m)).flush().good();
    }
    if (ok) std::filesystem::rename(tmp, file, ec);
    if (!ok || ec) { std::filesystem::remove(tmp, ec); return false; }
    return true;
}

// A run that takes pictures or measures frames by script: it waits for DLSS before the first frame, so every frame is what
// it was when Streamline always came first.
inline bool pictureRun(const std::function<const char*(const char*)>& env)
{
    auto set = [&](const char* name) { const char* v = env(name); return v && *v && std::strcmp(v, "0") != 0; };
    (void)set;
#if HE_FEATURE_PROFILER_CAPTURE
    if (set("HE_CAPTURE_FRAME") || set("HE_PROFILE_CAPTURE")) return true;
#endif
#if HE_FEATURE_TEST_HOOKS
    if (set("HE_DUMP_PATH")) return true;
#endif
    return false;
}

enum class Plan
{
    Off,    // Streamline is not touched
    Ask,    // started now, in NVIDIA's order, before the device (Vulkan) or the swapchain (D3D)
    Late,   // the remembered answer holds: started on a thread while the renderer draws
};
// HE_DLSS_START: "wait" always asks; "late" goes late in a picture run and with frame generation too (the only way to
// photograph and to test the late path there). `why`: for the log.
inline Plan choose(const Memo* memo, bool picture, const char* start, const char*& why)
{
    const bool wait = start && std::strcmp(start, "wait") == 0, late = start && std::strcmp(start, "late") == 0;
    why = !memo ? "nothing remembered for this driver, GPU and Streamline"
        : memo->unfinished >= kGiveUp ? "starting late failed here before"
        : wait ? "HE_DLSS_START=wait"
        : late ? nullptr
        : picture ? "a run that takes pictures or measures"
        : memo->frameGenUsed ? "frame generation was on the last time" : nullptr;
    return why ? Plan::Ask : Plan::Late;
}

// One piece of work on a thread of its own, taken over by the thread that started it.
class Job
{
public:
    ~Job() { stop(); }
    // `work` asks `cancelled` between its steps; a step under way always finishes (nothing in NVIDIA's code can be stopped).
    void run(std::function<void(const std::atomic<bool>& cancelled)> work)
    {
        stop();
        m_cancel = false;
        m_done = false;
        m_thread = std::thread([this, work = std::move(work)] { work(m_cancel); m_done.store(true, std::memory_order_release); });
    }
    bool running() const { return m_thread.joinable(); }   // until take() or stop()
    // True once, when the work is through: from then on everything it wrote belongs to the caller.
    bool take()
    {
        if (!running() || !m_done.load(std::memory_order_acquire)) return false;
        m_thread.join();
        return true;
    }
    void cancel() { m_cancel = true; }
    // Cancels, waits for the step under way. True when there was work to end.
    bool stop()
    {
        if (!running()) return false;
        cancel();
        m_thread.join();
        return true;
    }

private:
    std::thread       m_thread;
    std::atomic<bool> m_cancel{ false }, m_done{ false };
};
} // namespace HE::dlssstart
