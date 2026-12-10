#pragma once
// The per-frame driver of the Runtime Virtual Texture for the landscape of a world (Thema 333 steps 4 and 5,
// docs/rvt-design-2026-11-04.md; the tile landscape's ground since Thema 326 / 355).
//
// Owned by the application (the editor, the game), called once per frame after the world tick, off by default.
//
// The ground of the tile landscape (LandscapeRuntime) is drawn from pages of ONE pool. Per frame, and what it costs when
// nothing happened (nothing: no page is painted, no texture uploaded):
//
//   1. builds the page views and the consumer from the landscape material when it writes a virtual texture, and places the
//      volumes (a fine one, and a coarser one around it for a world larger than that; RvtLandscapeTiles.cpp);
//   2. asks the page manager for what the camera needs across the volumes (RvtManager::updateAll: new pages, stale pages,
//      ranked together, one budget) and paints exactly those;
//   3. uploads a volume's page table when it changed;
//   4. tells the renderer (IRenderer::SetRvtTileGround) to draw the ground with the consumer once the first fill is complete.
#include <HorizonScene/LandscapeMeter.h>
#include <HorizonScene/RuntimeVirtualTexture.h>
#include <unordered_map>
#include <MaterialGraph/RvtSplit.h>
#include <Types/UUID.h>
#include <entt/entt.hpp>
#include <glm/vec2.hpp>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class HorizonWorld;
class ContentManager;
class IRenderer;
struct MaterialComponent;
struct MaterialAsset;
namespace HE { struct ProjectRvtSettings; }

namespace HE::landscape
{
    class RvtLandscape
    {
    public:
        struct Settings
        {
            uint32_t poolSlots        = 512;     // physical pages (3 x 136^2 x 4 B each = 0.22 MB): the memory budget; fixed at the first attach
            uint32_t maxPagesPerFrame = 8;       // painted per frame, summed over everything stale or new, all landscapes; fixed at the first attach
            float    metersPerTexel   = 0.25f;   // mip 0
            float    nearRadiusM      = 64.0f;   // half extent around the camera that is served at mip 0
            // Native near view: the ground closer than the distance where one mip-0 texel covers one pixel keeps the landscape's
            // own material (sharp at any distance), the rest is drawn from the pages. Off by default (it costs more, ProjectSettings.h).
            bool     tileNativeNear   = false;
        };
        struct FrameStats
        {
            uint32_t pagesPainted  = 0;    // this frame, all volumes
            uint32_t pagesStale    = 0;    // pages marked stale (in at least one layer) this frame
            uint32_t layersStale[3] = { 0, 0, 0 };   // of those, how many had layer k (colour, normal, AO + roughness) marked this frame
            uint32_t tablesUploaded = 0;
            uint32_t attaches      = 0;    // volumes made this frame
            uint32_t detaches      = 0;    // volumes given back this frame
            uint32_t activeSegments = 0;   // 1 while the ground is drawn from the pages
            double   paintMs       = 0.0;   // wall clock of the whole painting of this frame (what the user feels, on every backend)
            uint32_t feedbackPages = 0;    // pages the GPU feedback holds wanted now (0 on a backend without it)
        };

        RvtLandscape(ContentManager& cm, IRenderer& renderer);
        ~RvtLandscape();
        RvtLandscape(const RvtLandscape&) = delete;
        RvtLandscape& operator=(const RvtLandscape&) = delete;

        // Whether RVT is wanted at all (editor + game): the global switch (Preferences > Rendering in the editor, the exported
        // config.json in the game) on a backend that can hold a virtual texture (Capabilities::supportsRvt, which also covers GL
        // without enough texture units and Vulkan at the sampler minimum). HE_RVT=1 / HE_RVT=0 in the environment force it on / off
        // (the witnesses and the MCP loop rely on that). Callers hand the answer to matSetRvtEnabled too, so a material generated
        // with RVT off is the inline graph (RvtSplit.h).
        static bool     wanted(bool userSwitch, bool backendCan);
        // Pool, texel size, radii, paint budget and the native near view: the project's tuning (Config/ProjectSettings.json "rvt",
        // Project Settings > World > Virtual Texture), read by editor and game.
        static Settings settingsFromProject(const HE::ProjectRvtSettings& p);

        // The pool size and the texel size shape the pool and every volume: a change of either gives every landscape back and
        // starts over with the next tick (one rebuild, never one per frame: the editor changes them only on commit). The
        // radii and the paint budget are read every tick and change live.
        void             setSettings(const Settings& s);
        const Settings&  settings() const { return m_settings; }

        // Once per frame, after the world tick. `live` is the world the renderer draws.
        FrameStats tick(HorizonWorld& live, const glm::vec3& cameraPos);
        // The projection the near radius is measured against (vertical field of view, image height in pixels): the native
        // near view swaps a chunk where a mip-0 texel shrinks below a pixel. Unset = 60 degrees, 1080 px.
        void setView(float fovYRadians, float viewportHeightPx) { m_fovY = fovYRadians; m_viewportH = viewportHeightPx; }
        // The distance from the camera beyond which the pages are sharp enough (one mip-0 texel per pixel). For a texel of
        // `metersPerTexel`; without one, the setting's. A volume too large for the setting has a coarser texel (attach clamps
        // it to 2048 pages a side), and its radii must follow THAT texel: with the setting's, a 100 km landscape at the
        // 1.6 cm preset swapped to 0.5 m pages from 15 m out, a blurred ring where the native material belonged.
        float nativeNearRadius(float metersPerTexel = 0.0f) const;
        // Gives the ground back to its material: the renderer stops swapping, the volumes and the pool go.
        void detach();
        // Draws the ground from its own material for a moment (a comparison) and back, without touching anything else.
        void pauseSwap(bool paused);
        // The editor's RVT debug view is on (View Mode > Virtual Texture): the page tables carry the stale mark
        // (rvt::kPageTableStale) and are uploaded again when a page turns stale or is repainted. Off, nothing differs.
        void setDebugView(bool on) { m_debugView = on; }
        bool debugView() const { return m_debugView; }

        // What a debug view shows (editor: the RVT debug view, step 5): the driver's state as of the last tick, and the
        // mip-0 page map of the ground's fine volume. A snapshot, copied: nothing in it points into the driver.
        struct DebugInfo
        {
            bool     running = false;       // the pool exists
            uint32_t poolSlots = 0, resident = 0, stale = 0, starved = 0;
            double   lastPaintMs = 0.0;     // painting of the last tick that painted anything
            uint32_t lastPagesPainted = 0;
            uint64_t pagesPaintedTotal = 0;
            uint32_t materialsRegistered = 0;
            int      gridSide = 0;          // mip-0 pages per side of the shown volume (0 = none)
            std::vector<uint8_t> grid;      // gridSide^2 cells, row-major: 0 missing, 1 resident, 2 resident but stale
            float    metersPerPage = 0.0f;  // mip-0 page edge in metres
        };
        DebugInfo debugInfo() const;

        bool active() const;                                  // the ground is drawn from pages
        const rvt::RvtManager* manager() const { return m_manager.get(); }
        // The tile ground drawn once with its material, straight down over the absolute XZ rectangle [minAbs, maxAbs]: the base colour
        // layer view (sRGB, unlit), px x px RGBA8, row-major from (minAbs.x, minAbs.y). What the editor bakes the far image from
        // (LandscapeFarBake). False: no layer view (RVT off, a material that writes no virtual texture, no tick yet), or the backend
        // cannot read the ground back (Capabilities::landscapeGroundImage).
        bool renderTileGroundImage(HorizonWorld& live, const glm::dvec2& minAbs, const glm::dvec2& maxAbs, uint32_t px, std::vector<uint8_t>& rgba);
        // What the layer views were cut from (tileGroundKey), 0 = none: a far image baked from them is stale when it changes.
        uint64_t tileGroundMaterialKey() const { return m_tiles.key; }
        uint64_t pagesPaintedTotal() const { return m_paintedTotal; }
        // How late a page is and what painting costs (LandscapeMeter.h): ticks from a pixel's first report of a page that was not
        // there to its painting, and the wall time of each frame's painting. resetMeter() starts a measurement.
        const LandscapeSeries& pageWaitTicks() const { return m_pageWaitTicks; }
        const LandscapeSeries& paintMsPerFrame() const { return m_paintMsSeries; }
        void resetMeter() { m_pageWaitTicks.clear(); m_paintMsSeries.clear(); m_fbFirst.clear(); }
        std::string meterReport() const;
        uint32_t materialsRegistered() const { return m_materialsRegistered; }   // view + consumer materials made so far

    private:
        bool ensurePool();
        void note(const std::string& why);

        ContentManager& m_cm;
        IRenderer&      m_renderer;
        Settings        m_settings;

        std::unique_ptr<rvt::RvtManager>  m_manager;      // one, shared: the pool is one
        uint32_t        m_pagePx = 0;
        bool            m_poolMade = false;
        bool            m_paused = false;
        bool            m_debugView = false;
        FrameStats      m_lastPainting;              // the last tick that painted a page (for the debug view)
        uint64_t        m_paintedTotal = 0;
        std::unordered_map<uint32_t, uint64_t> m_fbFirst;   // feedback key -> the tick it was first reported in (pages not painted yet)
        LandscapeSeries m_pageWaitTicks, m_paintMsSeries;
        std::chrono::steady_clock::time_point m_lastPaintAt = std::chrono::steady_clock::now();   // the last tick that painted a page
        uint64_t        m_ticks = 0;
        uint32_t        m_materialsRegistered = 0;
        std::string     m_lastNote;
        uint32_t        m_lastStarved = 0;
        bool            m_starvedWarned = false;
        // The pool grows while the view wants more pages than fit (growPoolIfShort): Settings::poolSlots is where it starts.
        uint32_t        m_fullTicks = 0;      // ticks in a row the pool was full and short
        double          m_msPerPage = 0.0;    // what a page has cost lately (the paint budget's divisor), 0 = not known yet
        uint32_t        m_growCooldown = 0;   // ticks to wait after a growth before judging again
        bool            m_growRefused = false;
        void growPoolIfShort(const rvt::Stats& ms, uint32_t feedbackPages);
        float           m_fovY = 1.0471976f;         // setView
        float           m_viewportH = 1080.0f;
        // The GPU feedback, kept for a while: a frame samples one pixel in 64, so a page stays wanted for kFeedbackTicks ticks
        // after it was last reported (key -> tick). Without that, a page some pixels need would be evictable 63 frames in 64.
        std::unordered_map<uint32_t, uint64_t> m_feedback;
        // A report's age for the ranking (rvt::ViewDesc::requestedAge), in steps of 8 ticks: one pixel of each 8x8 cell reports a
        // frame, so a page in view is reported every few ticks and one tick more or less says nothing.
        // Past kFeedbackViewTicks (the 64 frames of that cycle and a few for the read-back) the page is out of view.
        static constexpr uint64_t kFeedbackViewTicks = 72;
        uint16_t feedbackAge(uint64_t reportedTick) const
        {
            const uint64_t age = m_ticks - reportedTick;
            return age > kFeedbackViewTicks ? rvt::kRvtReportOutOfView : uint16_t(age / 8);
        }
        std::vector<uint32_t> m_feedbackScratch;

        // ── The tile landscape's ground (LandscapeRuntime, Thema 326; RvtLandscapeTiles.cpp) ──
        // No scratch copy: a page is the live ground, drawn by the renderer's landscape provider
        // in an otherwise empty world. The volume is the whole world where the table can hold it, else a square around the camera
        // that is replaced, once its successor is filled, when the camera leaves its inner half.
        struct TileGround
        {
            uint64_t   key = 0;                  // what the views and the consumer were built from (tileGroundKey); 0 = nothing built
            uint64_t   failedKey = 0;            // a material that cannot be split is not tried again until it changes
            uint32_t   seasonKey = 0;            // the season the pages were painted at (rvtSeasonKey)
            HE::UUID   view[3], consumer;        // kept for good (same ids, new graphs)
            bool       seen[3] = { false, false, false };
            HE::UUID   farView;                  // the final base colour, live part included: what the far image is baked from
            bool       farSeen = false;
            uint16_t   volume = 0, pending = 0;
            bool       volumeLive = false, pendingLive = false;
            bool       updated = false, pendingUpdated = false;   // the manager has looked at it (missing() means something)
            glm::dvec2 anchor{ 0.0 }, pendingAnchor{ 0.0 };       // absolute XZ of the min corner; the manager counts from there (floats)
            glm::dvec2 writtenAt{ 1e300 };       // anchor - world origin the consumer's volume vector holds
            uint16_t   writtenVolume = 0xFFFF;
            uint64_t   uploadedVersion = ~0ull;
            bool       filled = false, swapOn = false;
            std::shared_ptr<HorizonWorld> scratch;   // empty: what a page camera sees besides the ground
            // The second tier (topic 355, step 11's acceptance): a world larger than the volume above has a second, coarser
            // one around it, read where the fine one ends. The fine volume is at most 2048 pages a side (4.2 km at 1.6 cm),
            // tiles are loaded to 8 km, and between the two every fragment ran the whole landscape material: on Catania the
            // G-buffer was 6 ms against the single landscape's 2 ms. Its texel is the fine one's times a power of two, chosen so
            // the square reaches the store's load radius whatever quarter of it the camera stands in. Its own consumer (the
            // same graph: another table, other volume vectors). It moves with the camera like the fine one, with no successor.
            struct Far
            {
                HE::UUID   consumer;
                uint16_t   volume = 0;
                bool       volumeLive = false, updated = false, filled = false, swapOn = false;
                glm::dvec2 anchor{ 0.0 };
                glm::dvec2 writtenAt{ 1e300 };
                uint16_t   writtenVolume = 0xFFFF;
                uint64_t   uploadedVersion = ~0ull;
                float      texelM = 0.0f;
            } far_;   // (not `far`: the Windows headers define that name away)
        };
        TileGround m_tiles;
        glm::dvec2 m_tileCam{ 0.0 };   // the camera's absolute XZ of this tick (tileGroundVolumes), for the far tier's rectangle
        bool tileGroundWanted(HorizonWorld& live);                                  // builds the materials; false = no tile ground to serve
        void tileGroundVolumes(HorizonWorld& live, const glm::dvec2& camAbs, FrameStats& st);
        void tileGroundViews(const glm::dvec2& camAbs, std::vector<rvt::VolumeView>& views);
        bool tileGroundOwns(uint16_t volume) const
        {
            return (m_tiles.volumeLive && m_tiles.volume == volume) || (m_tiles.pendingLive && m_tiles.pending == volume)
                || (m_tiles.far_.volumeLive && m_tiles.far_.volume == volume);
        }
        uint32_t paintTileGround(HorizonWorld& live, uint16_t volume, const std::vector<rvt::PageRender>& pages);
        void tileGroundTables(HorizonWorld& live, FrameStats& st);
        bool giveTileTable(uint16_t volume, const HE::UUID& consumer, uint64_t& uploadedVersion, uint64_t version);
        void removeTileGround();
    };

    // The tile ground's material as one graph with every parameter at the value the ground is drawn with (the asset's, then the
    // landscape entity's overrides): what the page views, the consumer and the RVT-free stand-in are cut from. `key` changes
    // whenever the result would; 0 = the material is not there or has no graph.
    uint64_t tileGroundKey(ContentManager& cm, const HE::UUID& source, const MaterialComponent* mc);
    // The material whose graph `material` is drawn from: itself, or for a material instance (it has no graph of its own) its
    // parent, followed up to 8 levels; the instance's parameters and switches go on top (tileGroundGraph). Null = no graph
    // (a packaged material). The pointer lives until the next asset load.
    const MaterialAsset* groundGraphSource(ContentManager& cm, const HE::UUID& material);
    // Seasons (Thema 330 step 5): a material that calls MF_Season paints the season of the moment into its pages (the page
    // paint reads the live lighting block). The season is rounded to 1/16 of a step: a change of that repaints the pages, so a
    // fade costs at most 16 repaints per season and a hard switch one. 0 = the material reads no season (or there is no sky).
    uint32_t rvtSeasonKey(HorizonWorld& live, const MaterialAsset* material);
    bool     tileGroundGraph(ContentManager& cm, const HE::UUID& source, const MaterialComponent* mc, MaterialGraph& out);
}
