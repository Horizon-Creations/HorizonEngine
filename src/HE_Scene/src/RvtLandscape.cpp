#include <HorizonScene/RvtLandscape.h>
#include <HorizonScene/HorizonWorld.h>
#include <ContentManager/ContentManager.h>
#include <Diagnostics/Log.h>
#include <Diagnostics/Profiler.h>
#include <MaterialGraph/RvtLookup.h>
#include <Renderer/IRenderer.h>
#include <Project/ProjectSettings.h>   // ProjectRvtSettings
#include <algorithm>
#include <chrono>
#include <cmath>
#include <unordered_map>
#include <vector>

namespace HE::landscape
{

RvtLandscape::RvtLandscape(ContentManager& cm, IRenderer& renderer) : m_cm(cm), m_renderer(renderer) {}

RvtLandscape::~RvtLandscape() { detach(); }

std::string RvtLandscape::meterReport() const
{
    char b[256];
    std::snprintf(b, sizeof(b), "page wait in frames p50/p95/max %.0f/%.0f/%.0f (%llu pages asked for and painted); painting ms a frame p50/p95/max %.2f/%.2f/%.2f",
                  double(m_pageWaitTicks.at(0.5)), double(m_pageWaitTicks.at(0.95)), double(m_pageWaitTicks.max()),
                  static_cast<unsigned long long>(m_pageWaitTicks.total), double(m_paintMsSeries.at(0.5)), double(m_paintMsSeries.at(0.95)),
                  double(m_paintMsSeries.max()));
    return b;
}

void RvtLandscape::note(const std::string& why)
{
    // Says once per change why the driver is idle (a silent driver is indistinguishable from a broken one), and every 600th
    // call as a sign of life.
    if (m_lastNote != why || m_ticks % 600 == 0)
    {
        m_lastNote = why;
        HE_LOG_INFO(Scene, "RvtLandscape: %s (tick %llu)", why.c_str(), static_cast<unsigned long long>(m_ticks));
    }
}

// While the camera wants more pages than the pool holds, the same pages are thrown out and painted again every frame (the 100 km
// tile world in flight: ~1350 wanted, 1024 slots, 8 repaints a frame at ~4 ms each). So the pool grows: once it has been full and
// short for kShortTicks ticks in a row (a request that found no slot, or more pages wanted by the GPU feedback than it holds), its
// limit rises by a quarter, in whole 64-page steps, up to 2048 (the page table's slot field and the backends' limit) and as far as
// the renderer agrees (Metal refuses past 70 % of the device's working set). The memory follows use: the renderer allocates the
// arrays as pages arrive and shrinks them when they go unused, so a larger limit costs nothing until the view needs it.
void RvtLandscape::growPoolIfShort(const rvt::Stats& ms, uint32_t feedbackPages)
{
    constexpr uint32_t kShortTicks = 8, kCooldownTicks = 30, kMaxSlots = 2048;
    if (m_growCooldown > 0) { --m_growCooldown; return; }
    const bool full = ms.resident >= ms.poolSlots && m_manager->freeSlots() == 0;
    const bool short_ = ms.starved > m_lastStarved || feedbackPages > ms.poolSlots;
    m_fullTicks = (full && short_) ? m_fullTicks + 1 : 0;
    if (m_fullTicks < kShortTicks || m_growRefused || ms.poolSlots >= kMaxSlots) return;
    m_fullTicks = 0;
    const uint32_t want = std::min(kMaxSlots, ((std::max(ms.poolSlots + ms.poolSlots / 4, feedbackPages + feedbackPages / 8) + 63u) / 64u) * 64u);
    if (!m_renderer.GrowRvtPoolSlots(want))
    {
        m_growRefused = true;
        HE_LOG_INFO(Scene, "RvtLandscape: the pool stays at %u pages (the renderer cannot give it %u)", ms.poolSlots, want);
        return;
    }
    m_manager->growPool(want);
    m_growCooldown = kCooldownTicks;
    HE_LOG_INFO(Scene, "RvtLandscape: pool grew %u -> %u pages (%u wanted by the view)", ms.poolSlots, want, feedbackPages);
}

bool RvtLandscape::ensurePool()
{
    if (m_poolMade) return true;
    m_fullTicks = m_growCooldown = 0;
    m_growRefused = false;
    m_pagePx = static_cast<uint32_t>(rvt::VolumeLayout(rvt::VolumeDesc{}).physicalPageSize());
    if (!m_renderer.CreateRvtPool(m_settings.poolSlots, m_pagePx))
    {
        HE_LOG_WARN(Scene, "RvtLandscape: the renderer could not make a pool of %u pages", m_settings.poolSlots);
        return false;
    }
    m_manager = std::make_unique<rvt::RvtManager>(m_settings.poolSlots, m_settings.maxPagesPerFrame, /*pinnedMips=*/1);
    // The tile ground's top pages are 1-4 km of landscape each: three in one tick (after the volume moved) were 40 ms.
    m_manager->setWidePageMeters(1000.0f);
    m_poolMade = true;
    HE_LOG_INFO(Scene, "RvtLandscape: pool of %u pages of %u px (%.0f MB), %u painted per frame", m_settings.poolSlots, m_pagePx,
                double(m_settings.poolSlots) * m_pagePx * m_pagePx * 12.0 / (1024.0 * 1024.0), m_settings.maxPagesPerFrame);
    return true;
}

bool RvtLandscape::active() const { return m_tiles.swapOn; }

// The swap itself is decided every tick (tileGroundTables), from this.
void RvtLandscape::pauseSwap(bool paused) { m_paused = paused; }

float RvtLandscape::nativeNearRadius(float metersPerTexel) const
{
    // One mip-0 texel per pixel: a texel of t metres at distance d covers t * H / (2 d tan(fov/2)) pixels.
    const float t = std::max(metersPerTexel > 0.0f ? metersPerTexel : m_settings.metersPerTexel, 1e-3f);
    return t * std::max(m_viewportH, 1.0f) / (2.0f * std::tan(std::clamp(m_fovY, 0.05f, 3.0f) * 0.5f));
}

RvtLandscape::Settings RvtLandscape::settingsFromProject(const HE::ProjectRvtSettings& p)
{
    Settings s;
    s.poolSlots         = static_cast<uint32_t>(p.poolPages);
    s.maxPagesPerFrame  = static_cast<uint32_t>(p.maxPagesPerFrame);
    s.metersPerTexel    = p.metersPerTexel;
    s.nearRadiusM       = p.nearRadiusM;
    s.tileNativeNear    = p.tileNativeNear;
    return s;
}

bool RvtLandscape::wanted(bool userSwitch, bool backendCan)
{
    // Read here and not cached with the switch: only the environment is constant for the process, the switch is not.
    static const int env = [] { const char* v = std::getenv("HE_RVT"); return (v && *v) ? (*v == '0' ? 0 : 1) : -1; }();
    return backendCan && (env >= 0 ? env == 1 : userSwitch);
}

void RvtLandscape::setSettings(const Settings& s)
{
    const bool rebuild = m_poolMade && (s.poolSlots != m_settings.poolSlots || s.metersPerTexel != m_settings.metersPerTexel);
    m_settings = s;
    if (rebuild) detach();   // the next tick attaches again with the new pool and texel size
    if (m_manager) m_manager->setMaxRendersPerFrame(s.maxPagesPerFrame);
}

RvtLandscape::DebugInfo RvtLandscape::debugInfo() const
{
    DebugInfo d;
    d.running = m_poolMade && m_manager;
    d.lastPaintMs = m_lastPainting.paintMs;
    d.lastPagesPainted = m_lastPainting.pagesPainted;
    d.pagesPaintedTotal = m_paintedTotal;
    d.materialsRegistered = m_materialsRegistered;
    if (!d.running) return d;
    const rvt::Stats ms = m_manager->stats();
    d.poolSlots = ms.poolSlots; d.resident = ms.resident; d.stale = ms.dirty; d.starved = ms.starved;
    // The page map of the ground's fine volume.
    if (m_tiles.volumeLive && m_manager->hasVolume(m_tiles.volume))
    {
        const uint16_t vol = m_tiles.volume;
        const rvt::VolumeLayout& L = m_manager->layout(vol);
        d.gridSide = L.pagesPerSide(0);
        d.metersPerPage = L.pageMeters(0);
        d.grid.assign(size_t(d.gridSide) * size_t(d.gridSide), 0);
        for (int y = 0; y < d.gridSide; ++y)
            for (int x = 0; x < d.gridSide; ++x)
            {
                const rvt::PageKey k{ vol, uint8_t(0), uint16_t(x), uint16_t(y) };
                if (m_manager->isResident(k)) d.grid[size_t(y) * size_t(d.gridSide) + size_t(x)] = m_manager->isDirty(k) ? 2 : 1;
            }
    }
    return d;
}

void RvtLandscape::detach()
{
    removeTileGround();
    if (m_poolMade) m_renderer.DestroyRvtPool();
    m_poolMade = false;
    m_manager.reset();
    m_lastStarved = 0;
    m_starvedWarned = false;
}

RvtLandscape::FrameStats RvtLandscape::tick(HorizonWorld& live, const glm::vec3& cameraPos)
{
    FrameStats st;
    ++m_ticks;
    if (!m_renderer.GetCapabilities().supportsRvt) { note("idle: the renderer cannot hold a virtual texture (Capabilities::supportsRvt)"); return st; }

    // The tile landscape's ground (RvtLandscapeTiles.cpp); its position is absolute (the floating origin added).
    bool tiles = false;
    {
        HE_PROFILE_SCOPE_N("Rvt::tileWanted");
        tiles = tileGroundWanted(live);
    }
    const glm::dvec2 camAbs(double(cameraPos.x) + live.origin().x, double(cameraPos.z) + live.origin().z);
    if (!tiles)
    {
        if (m_poolMade) { m_renderer.DestroyRvtPool(); m_poolMade = false; m_manager.reset(); m_lastStarved = 0; m_starvedWarned = false; }
        note("idle: no tile landscape whose material writes a virtual texture in the world");
        return st;
    }
    if (!ensurePool()) { note("idle: the renderer made no page pool"); return st; }
    {
        HE_PROFILE_SCOPE_N("Rvt::tileVolumes");
        tileGroundVolumes(live, camAbs, st);
    }


    // The GPU feedback (a backend that has it): the pages pixels asked for, kept wanted for a while after their last report.
    {
        HE_PROFILE_SCOPE_N("Rvt::feedback");
        constexpr uint64_t kFeedbackTicks = 120;
        m_feedbackScratch.clear();
        if (m_renderer.ReadRvtFeedback(m_feedbackScratch))
        {
            for (uint32_t k : m_feedbackScratch)
            {
                m_feedback[k] = m_ticks;
                m_fbFirst.try_emplace(k, m_ticks);   // the meter: when this page was first asked for
            }
            // A page that was there all along is never painted: its entry goes with its report.
            if (m_fbFirst.size() > 8192)
                for (auto it = m_fbFirst.begin(); it != m_fbFirst.end();)
                    it = m_ticks - it->second > 600 ? m_fbFirst.erase(it) : std::next(it);
            for (auto it = m_feedback.begin(); it != m_feedback.end();)
                it = m_ticks - it->second > kFeedbackTicks ? m_feedback.erase(it) : std::next(it);
        }
        else m_feedback.clear();
        // What the view wants now: the pool grows by this number, and the reports of ground the camera has left are not it.
        st.feedbackPages = 0;
        for (const auto& f : m_feedback) st.feedbackPages += m_ticks - f.second <= kFeedbackViewTicks;
    }

    // What the camera needs across the ground's volumes, ranked together, one budget; exactly that is painted.
    std::vector<rvt::VolumeView> views;
    tileGroundViews(camAbs, views);
    m_manager->beginFrame();
    // A time budget for the painting, once the first fill is done (until then the ground is drawn without the pages, and the fill
    // should be over quickly): as many pages as fit in kPaintBudgetMs at the cost a page has had lately, at least one, at most the
    // setting. A tile-ground page renders its three layers as three frames (~4 ms on the 100 km Catania), so eight a frame were
    // 30 ms in flight; the pages a fast camera wants then arrive a few frames later, over the coarser page that stands in for them.
    {
        static const double kPaintBudgetMs = [] { const char* v = std::getenv("HE_RVT_PAINT_BUDGET_MS"); return (v && *v) ? std::atof(v) : 6.0; }();
        const bool allFilled = !((m_tiles.volumeLive && !m_tiles.filled) || (m_tiles.far_.volumeLive && !m_tiles.far_.filled));
        uint32_t pages = m_settings.maxPagesPerFrame;
        if (kPaintBudgetMs > 0.0 && allFilled && m_msPerPage > 0.0)
            pages = std::clamp(uint32_t(kPaintBudgetMs / m_msPerPage), 1u, std::max(1u, m_settings.maxPagesPerFrame));
        // The time above is the CPU's; the GPU says what it has not finished. Page renders still queued from earlier ticks mean
        // the GPU is behind: more only wait behind them, and once Metal's 64 command buffers are taken the next frame blocks
        // (a 35-40 ms tick every few frames in flight over the tile Catania). Counted in layers: a page is up to three.
        static const uint32_t kMaxInFlight = [] { const char* v = std::getenv("HE_RVT_MAX_IN_FLIGHT"); return (v && *v) ? uint32_t(std::max(0, std::atoi(v))) : 6u; }();
        // The pages pixels ask for right now are not held to the setting, only to the time: at 300 m/s over 1.6 cm texels the view
        // wants 10-17 new pages a frame, and with the setting's 8 the near ground fell behind for good (sharpness 2.2 -> 0.6).
        // Measured on that flight (M5, 3200 x 1800): 3 ms does not keep up (1.6), 4 ms does (2.2) at +2 ms a frame, 6 ms is +4.5 ms.
        static const double kReportedBudgetMs = [] { const char* v = std::getenv("HE_RVT_REPORTED_BUDGET_MS"); return (v && *v) ? std::atof(v) : 4.0; }();
        uint32_t reported = pages;
        if (kReportedBudgetMs > 0.0 && allFilled && m_msPerPage > 0.0)
            reported = std::clamp(uint32_t(kReportedBudgetMs / m_msPerPage), pages, uint32_t(ProjectRvtSettings::kMaxPagesPerFrame));
        if (allFilled && kMaxInFlight > 0 && m_renderer.RvtPageRendersInFlight() > kMaxInFlight) pages = reported = 0;
        m_manager->setMaxRendersPerFrame(pages);
        m_manager->setMaxReportedRendersPerFrame(reported);
    }
    const auto paintT0 = std::chrono::steady_clock::now();
    if (!views.empty())
    {
        std::vector<rvt::PageRender> renders;
        {
            HE_PROFILE_SCOPE_N("Rvt::updateAll");
            renders = m_manager->updateAll(views);
        }
        HE_PROFILE_SCOPE_N("Rvt::paint");
        // All the pages of this tick between one Begin and one End: a backend whose page is the general still frame keeps one
        // page-size set across them instead of building and repairing it around every page. Closed on every way out.
        struct PageBracket
        {
            IRenderer& r; bool open = false;
            PageBracket(IRenderer& rr, bool on, uint32_t px) : r(rr), open(on) { if (open) r.BeginRvtPages(px); }
            ~PageBracket() { if (open) r.EndRvtPages(); }
        } bracket(m_renderer, !renders.empty(), static_cast<uint32_t>(m_pagePx));
        std::unordered_map<uint16_t, std::vector<rvt::PageRender>> perVolume;
        for (const rvt::PageRender& r : renders) perVolume[r.key.volume].push_back(r);
        for (auto& kv : perVolume)
            if (tileGroundOwns(kv.first)) st.pagesPainted += paintTileGround(live, kv.first, kv.second);
        m_paintedTotal += st.pagesPainted;
        // The meter: a first paint of a page a pixel asked for ends that page's wait.
        for (const rvt::PageRender& r : renders)
        {
            if (r.repaint) continue;
            const auto it = m_fbFirst.find(rvtFeedbackKey(r.key.volume, r.key.mip, r.key.x, r.key.y));
            if (it == m_fbFirst.end()) continue;
            m_pageWaitTicks.add(static_cast<float>(m_ticks - it->second));
            m_fbFirst.erase(it);
        }
    }
    st.paintMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - paintT0).count();
    m_paintMsSeries.add(static_cast<float>(st.paintMs));
    if (st.pagesPainted)
    {
        m_lastPainting = st;
        const double perPage = st.paintMs / double(st.pagesPainted);
        m_msPerPage = m_msPerPage > 0.0 ? 0.8 * m_msPerPage + 0.2 * perPage : perPage;   // what the paint budget divides by
    }
    {
        HE_PROFILE_SCOPE_N("Rvt::tileTables");
        tileGroundTables(live, st);
    }


    const rvt::Stats ms = m_manager->stats();
    growPoolIfShort(ms, st.feedbackPages);
    // One warning per episode: a pool that is too small starves every frame, and the number alone changes the text each time.
    if (ms.starved > m_lastStarved)
    {
        if (!m_starvedWarned && m_growRefused)
            HE_LOG_WARN(Scene, "RvtLandscape: the pool is full (%u of %u pages) and cannot grow: %u request(s) found no slot; raise poolSlots or lower the activation radius",
                        ms.resident, ms.poolSlots, ms.starved - m_lastStarved);
        m_starvedWarned = m_growRefused;
        m_lastStarved = ms.starved;
    }
    else m_starvedWarned = false;
    note("running");

    // Activity only: an idle frame says nothing, so a log of a quiet scene is quiet and a stroke, a camera move or a tile
    // coming into range shows up.
    if (st.pagesPainted || st.pagesStale || st.tablesUploaded)
        HE_LOG_INFO(Scene, "RvtLandscape: %u page(s) painted, %u marked stale, %u table(s) uploaded, %u resident, %u stale, painting took %.1f ms; %u page(s) wanted by feedback",
                    st.pagesPainted, st.pagesStale, st.tablesUploaded, ms.resident, ms.dirty, st.paintMs, st.feedbackPages);
    return st;
}

} // namespace HE::landscape
