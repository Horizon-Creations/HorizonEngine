#include "doctest.h"
#include <Backends/Streamline/DlssStart.h>

#include <chrono>
#include <map>
#include <memory>

// The start of NVIDIA's Streamline beside the first frames (docs/dlss-start-2026-12-24.md): what is remembered between two
// starts, when a start may go late, and the thread it runs on. No machine in CI has the card, so the rules are pinned here.

using namespace HE::dlssstart;

namespace
{
Memo rtx()
{
    Memo m;
    m.key = { "vulkan", 0x10DE, 0x2786, "2604679168", "2.14.16", true };
    m.dlss.device = { "VK_KHR_push_descriptor", "VK_NVX_binary_import" };
    m.dlss.features12 = { "timelineSemaphore" };
    m.all = m.dlss;
    m.all.instance = { "VK_KHR_external_memory_capabilities" };
    m.all.device.push_back("VK_NV_optical_flow");
    m.all.features13 = { "synchronization2" };
    m.all.graphicsQueues = 1; m.all.computeQueues = 2;
    m.supported = m.reflex = m.frameGenDynamic = true;
    m.frameGenMax = 4;
    m.unfinished = 1;
    m.frameGenApps = { 11, 0xFFFFFFFFFFFFFFFFull };
    return m;
}

struct TempDir
{
    std::filesystem::path path = std::filesystem::temp_directory_path()
        / ("he_dlss_start_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    ~TempDir() { std::error_code ec; std::filesystem::remove_all(path, ec); }
};

std::string read(const std::filesystem::path& p)
{
    std::ifstream in(p, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}
} // namespace

TEST_CASE("DLSS start: the remembered answer comes back whole, for exactly the same driver, GPU and Streamline")
{
    const Memo m = rtx();
    Memo back;
    REQUIRE(fromText(toText(m), m.key, back));
    CHECK(back == m);

    const std::vector<std::function<void(Key&)>> changes = {
        [](Key& k) { k.api = "d3d12"; },     [](Key& k) { k.vendor = 0x1002; },        [](Key& k) { k.device = 0x2684; },
        [](Key& k) { k.driver = "2604679169"; }, [](Key& k) { k.streamline = "2.15.0"; }, [](Key& k) { k.frameGen = false; } };
    for (const auto& change : changes)
    {
        Key k = m.key;
        change(k);
        Memo untouched;
        CHECK_FALSE(fromText(toText(m), k, untouched));
        CHECK(untouched == Memo{});
    }
}

TEST_CASE("DLSS start: a damaged, cut or foreign cache file is a miss, never a wrong list")
{
    const Memo m = rtx();
    const std::string good = toText(m);
    Memo out;
    for (size_t n = 0; n < good.size(); ++n)   // every length a cut write can leave (the closing brace is the last byte)
        CHECK_FALSE(fromText(good.substr(0, n), m.key, out));

    // One changed byte: refused, or it did not change the content (blanks between the values).
    for (size_t i = 0; i < good.size(); ++i)
    {
        std::string bad = good;
        bad[i] = static_cast<char>(bad[i] ^ 0x01);
        Memo got;
        if (fromText(bad, m.key, got)) CHECK_MESSAGE(got == m, "byte ", i);
    }

    for (const char* text : { "", "null", "[]", "{}", "42", "{\"hash\":1}", "{\"hash\":\"x\",\"memo\":{}}", "{\"hash\":-1,\"memo\":[1,2]}",
                              "\xff\xfe\x00garbage", "{\"hash\":1,\"memo\":{\"key\":5}}" })
        CHECK_FALSE(fromText(text, m.key, out));

    // Another form of the file with a hash that fits: an older engine's, a field missing.
    nlohmann::json older = m;
    older.erase("frameGenApps");
    const std::string body = older.dump();
    const nlohmann::json file{ { "hash", Hpak::hash64(reinterpret_cast<const uint8_t*>(body.data()), body.size()) }, { "memo", older } };
    CHECK_FALSE(fromText(file.dump(), m.key, out));
    CHECK(out == Memo{});
}

TEST_CASE("DLSS start: the cache file is made with its folder, replaced when damaged, and one per API and GPU")
{
    TempDir dir;
    const Memo m = rtx();
    const std::filesystem::path file = fileFor(dir.path / "new", m.key);
    CHECK(file.filename() == "vulkan_10de_2786.json");
    Memo out;
    CHECK_FALSE(load(file, m.key, out));   // not there yet
    REQUIRE(save(file, m));
    REQUIRE(load(file, m.key, out));
    CHECK(out == m);
    { std::ofstream(file, std::ios::binary | std::ios::trunc) << "half a fi"; }
    CHECK_FALSE(load(file, m.key, out));
    REQUIRE(save(file, m));
    CHECK(read(file) == toText(m));
    size_t files = 0;
    for ([[maybe_unused]] const auto& e : std::filesystem::directory_iterator(file.parent_path())) ++files;
    CHECK(files == 1);   // no temporary file stays
    // A folder that cannot be made (a file is in its place): said, not thrown.
    CHECK_FALSE(save(file / "below" / "x.json", m));
}

TEST_CASE("DLSS start: late only with a remembered answer, and not where a run or the machine needs NVIDIA's order")
{
    constexpr uint64_t kGame = 7, kOther = 8;
    Memo m = rtx();
    m.unfinished = 0;
    const char* why = nullptr;
    CHECK(choose(nullptr, kGame, false, nullptr, why) == Plan::Ask);
    CHECK(why != nullptr);
    CHECK(choose(&m, kGame, false, nullptr, why) == Plan::Late);
    CHECK(why == nullptr);
    CHECK(choose(&m, kGame, true, nullptr, why) == Plan::Ask);        // a picture waits for DLSS
    CHECK(choose(&m, kGame, true, "late", why) == Plan::Late);        // unless the late path itself is to be photographed
    CHECK(choose(&m, kGame, false, "wait", why) == Plan::Ask);
    CHECK(choose(nullptr, kGame, false, "late", why) == Plan::Ask);   // nothing to make the device from
    m.supported = false;
    CHECK(choose(&m, kGame, false, nullptr, why) == Plan::Late);      // a remembered no is asked again, it costs nobody a wait

    // Frame generation: the program that had it on waits, another one on this machine does not, and one that ends without it
    // clears its own entry only.
    setFrameGenApp(m, kGame, true);
    setFrameGenApp(m, kGame, true);
    CHECK(choose(&m, kGame, false, nullptr, why) == Plan::Ask);
    CHECK(choose(&m, kGame, false, "late", why) == Plan::Late);
    CHECK(choose(&m, kOther, false, nullptr, why) == Plan::Late);
    setFrameGenApp(m, kOther, false);
    CHECK(choose(&m, kGame, false, nullptr, why) == Plan::Ask);
    setFrameGenApp(m, kGame, false);
    CHECK(m.frameGenApps == rtx().frameGenApps);

    m.unfinished = kGiveUp - 1;
    CHECK(choose(&m, kGame, false, nullptr, why) == Plan::Late);      // one start that was killed is no proof
    m.unfinished = kGiveUp;
    CHECK(choose(&m, kGame, false, nullptr, why) == Plan::Ask);
    CHECK(choose(&m, kGame, false, "late", why) == Plan::Ask);        // a machine that cannot is not talked into it
}

TEST_CASE("DLSS start: a late start counts as unfinished until frames went out through what it left")
{
    TempDir dir;
    Memo m = rtx();
    m.unfinished = 0;
    const std::filesystem::path file = fileFor(dir.path, m.key);
    REQUIRE(save(file, m));
    auto count = [&] { Memo now; REQUIRE(load(file, m.key, now)); return now.unfinished; };

    // The process goes with it: at the device, in NVIDIA's code, or at the first frames after the thread was through.
    { Trial t; REQUIRE(t.begin(file, m.key)); CHECK(count() == 1); }
    CHECK(count() == 1);
    { Trial t; REQUIRE(t.begin(file, m.key)); for (int i = 0; i < kProofFrames; ++i) t.frame(); }
    CHECK(count() == 2);
    const char* why = nullptr;
    REQUIRE(load(file, m.key, m));
    CHECK(choose(&m, 7, false, nullptr, why) == Plan::Ask);

    // It works: everything counted before is over, and nothing after it counts any more.
    m.unfinished = 1;
    REQUIRE(save(file, m));
    Trial t;
    REQUIRE(t.begin(file, m.key));
    CHECK(count() == 2);
    for (int i = 0; i <= kProofFrames; ++i) t.frame();
    CHECK(count() == 0);
    t.failed(); t.withdraw(); t.frame();
    CHECK(count() == 0);

    // Quit in good order before that: neither better nor worse than it was. A second game proved it meanwhile: that holds.
    REQUIRE(t.begin(file, m.key)); t.withdraw(); CHECK(count() == 0);
    REQUIRE(save(file, m));   // 1
    REQUIRE(t.begin(file, m.key)); t.withdraw(); CHECK(count() == 1);
    REQUIRE(t.begin(file, m.key));
    { Trial other; REQUIRE(other.begin(file, m.key)); other.works(); }
    t.withdraw(); CHECK(count() == 0);

    // It said no itself, or it ended badly.
    REQUIRE(t.begin(file, m.key)); t.failed(); CHECK(count() == kGiveUp);
    REQUIRE(save(file, m));
    REQUIRE(t.begin(file, m.key)); t.leave(); t.withdraw(); CHECK(count() == 2);

    // Only the count was touched, and where nothing can be written down no late start begins.
    Memo now;
    REQUIRE(load(file, m.key, now));
    now.unfinished = m.unfinished;
    CHECK(now == m);
    CHECK_FALSE(Trial{}.begin(dir.path / "none.json", m.key));
}

TEST_CASE("DLSS start: runs that take pictures or measure frames are recognised")
{
    std::map<std::string, std::string> vars;
    auto env = [&](const char* n) -> const char* { const auto it = vars.find(n); return it == vars.end() ? nullptr : it->second.c_str(); };
    CHECK_FALSE(pictureRun(env));
    vars["HE_EXIT_AFTER_FRAMES"] = "3";   // boots and leaves: takes no picture
    CHECK_FALSE(pictureRun(env));
    for (const char* n : { "HE_CAPTURE_FRAME", "HE_PROFILE_CAPTURE", "HE_DUMP_PATH", "HE_DUMP_LIVE", "HE_DUMP_UI" })
    {
        const std::string name(n);
        vars[n] = "";
        CHECK_MESSAGE(!pictureRun(env), name);
        vars[n] = "0";
        CHECK_MESSAGE(!pictureRun(env), name);
        vars[n] = "60";
        CHECK_MESSAGE(pictureRun(env), name);
        vars.erase(n);
    }
}

TEST_CASE("DLSS start: the thread's work is taken over once, when it is through")
{
    Job job;
    CHECK_FALSE(job.running());
    CHECK_FALSE(job.take());
    CHECK_FALSE(job.stop());

    std::atomic<bool> go{ false };
    int result = 0;
    job.run([&](const std::atomic<bool>& cancelled) { while (!go) std::this_thread::yield(); result = cancelled ? -1 : 7; });
    for (int frame = 0; frame < 100; ++frame)   // the frames meanwhile
    {
        CHECK(job.running());
        CHECK_FALSE(job.take());
    }
    go = true;
    while (!job.take()) std::this_thread::yield();
    CHECK(result == 7);
    CHECK_FALSE(job.running());
    CHECK_FALSE(job.take());   // once
    CHECK_FALSE(job.stop());
}

TEST_CASE("DLSS start: quitting while the thread works ends the step under way and no other")
{
    std::atomic<bool> inFirst{ false }, leaveFirst{ false }, ended{ false };
    bool secondRan = false;
    auto work = [&](const std::atomic<bool>& cancelled) {
        inFirst = true;
        while (!leaveFirst) std::this_thread::yield();   // slInit: nothing stops it
        if (!cancelled) secondRan = true;                // the device call
        ended = true;
    };
    {
        Job job;
        job.run(work);
        while (!inFirst) std::this_thread::yield();
        job.cancel();              // the renderer's Shutdown begins
        CHECK(job.running());
        leaveFirst = true;
        CHECK(job.stop());         // ... and waits before the device goes
        CHECK(ended.load());
        CHECK_FALSE(secondRan);
        CHECK_FALSE(job.take());   // nothing left to take over
    }
    // Through already but never taken over: stop() says there is something to shut down.
    {
        Job job;
        ended = false;
        job.run([&](const std::atomic<bool>&) { ended = true; });
        while (!ended) std::this_thread::yield();
        CHECK(job.stop());
        CHECK_FALSE(job.stop());
    }
    // A renderer that is gone without a word: the destructor waits too.
    ended = false;
    { Job job; job.run([&](const std::atomic<bool>& cancelled) { while (!cancelled) std::this_thread::yield(); ended = true; }); }
    CHECK(ended.load());
}
