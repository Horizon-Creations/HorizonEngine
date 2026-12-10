// The tile landscape's ground as a user of the Runtime Virtual Texture pool (Thema 326). See RvtLandscape.h, TileGround.
#include <HorizonScene/RvtLandscape.h>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/LandscapeRuntime.h>
#include <HorizonScene/Components/LandscapeWorldComponent.h>
#include <HorizonScene/Components/MaterialComponent.h>
#include <ContentManager/ContentManager.h>
#include <Diagnostics/Log.h>
#include <MaterialGraph/AutoLandscapeMaterial.h>
#include <MaterialGraph/MaterialGraph.h>
#include <MaterialGraph/RvtSplit.h>
#include <MaterialGraph/SeasonMaterialFunctions.h>
#include <HorizonScene/Components/EnvironmentComponent.h>
#include <Renderer/IRenderer.h>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace HE::landscape
{

const MaterialAsset* groundGraphSource(ContentManager& cm, const HE::UUID& material)
{
    HE::UUID id = material;
    for (int depth = 0; depth < 8; ++depth)   // an instance of an instance is legal; a cycle is not followed forever
    {
        const MaterialAsset* ma = cm.getMaterial(id);
        if (!ma) return nullptr;
        if (!ma->nodeGraphJson.empty()) return ma;
        if (ma->parentMaterialPath.empty()) return nullptr;
        const std::string parent = ma->parentMaterialPath;   // copied: loading the parent moves the pool `ma` lives in
        id = cm.loadAsset(parent);
    }
    return nullptr;
}

uint64_t tileGroundKey(ContentManager& cm, const HE::UUID& source, const MaterialComponent* mc)
{
    const MaterialAsset* gs = groundGraphSource(cm, source);
    const size_t graphSize = gs ? gs->nodeGraphJson.size() : 0;
    const MaterialAsset* ma = cm.getMaterial(source);   // after the parent's load
    if (!ma || graphSize == 0) return 0;
    uint64_t key = 0xcbf29ce484222325ULL;
    const auto mix = [&](const void* p, size_t n) {
        for (size_t i = 0; i < n; ++i) key = (key ^ static_cast<const uint8_t*>(p)[i]) * 0x100000001b3ULL;
    };
    const size_t sizes[2] = { graphSize, ma->customShaderFragGlsl.size() };
    mix(sizes, sizeof(sizes));
    mix(ma->shaderParamData.data(), ma->shaderParamData.size() * sizeof(float));
    mix(ma->instanceSwitchValues.data(), ma->instanceSwitchValues.size());   // an instance's switches (none on a material)
    if (mc)
        for (const MaterialParamOverride& o : mc->paramOverrides) { mix(o.name.data(), o.name.size()); mix(o.value, sizeof(o.value)); }
    return key ? key : 1;
}

uint32_t rvtSeasonKey(HorizonWorld& live, const MaterialAsset* material)
{
    if (!material || material->nodeGraphJson.find(kSeasonFunctionPath) == std::string::npos) return 0;
    for (auto [e, env] : live.registry().view<EnvironmentComponent>().each())
        return static_cast<uint32_t>(std::lround(::wrapSeason(env.season) * 16.0f)) % 64u + 1u;
    return 0;
}

bool tileGroundGraph(ContentManager& cm, const HE::UUID& source, const MaterialComponent* mc, MaterialGraph& out)
{
    const MaterialAsset* gs = groundGraphSource(cm, source);
    if (!gs || !materialGraphFromJson(gs->nodeGraphJson, out)) return false;
    const MaterialAsset* ma = cm.getMaterial(source);   // the instance itself: its parameter values and switches
    if (!ma) return false;
    for (MatGraphNode& n : out.nodes)
    {
        if (n.type == MatNodeType::StaticSwitch)
            for (size_t i = 0; i < ma->instanceSwitchNames.size() && i < ma->instanceSwitchValues.size(); ++i)
                if (ma->instanceSwitchNames[i] == n.s) n.p[0] = ma->instanceSwitchValues[i] ? 1.0f : 0.0f;
        if (n.type != MatNodeType::ParamFloat && n.type != MatNodeType::ParamColor && n.type != MatNodeType::ParamVec4
            && n.type != MatNodeType::ParamVec2 && n.type != MatNodeType::ParamBool)
            continue;
        for (size_t i = 0; i < ma->graphParamNames.size(); ++i)
            if (ma->graphParamNames[i] == n.s && ma->shaderParamData.size() >= (i + 1) * 4)
                for (size_t c = 0; c < 4; ++c) n.p[c] = ma->shaderParamData[i * 4 + c];
        if (mc)
            for (const MaterialParamOverride& o : mc->paramOverrides)
                if (o.name == n.s)
                    for (size_t c = 0; c < 4; ++c) n.p[c] = o.value[c];
    }
    return true;
}

namespace
{
    // The RVT name of the far-image cut (RvtLandscape::renderTileGroundImage): one no material uses.
    constexpr const char* kFarBakeRvtName = "__HE_FarImageBake";
    const MaterialComponent* tileGroundEntityMaterial(HorizonWorld& live)
    {
        for (auto [e, lw] : live.registry().view<LandscapeWorldComponent>().each())
            return live.registry().try_get<MaterialComponent>(e);
        return nullptr;
    }
}

bool RvtLandscape::tileGroundWanted(HorizonWorld& live)
{
    TileGround& t = m_tiles;
    const HE::LandscapeRuntime* rt = live.landscapeRuntime();
    if (!rt || !rt->active() || rt->materialId() == HE::UUID{} || !m_renderer.GetCapabilities().landscapeRvt)
    {
        removeTileGround();
        return false;
    }
    const HE::UUID source = rt->materialId();
    // The texture group's material is named by no entity: nothing else may have loaded it yet.
    if (!m_cm.getMaterial(source) && !rt->materialPath().empty() && !m_cm.resolveMaterialRef(source, rt->materialPath()))
        m_cm.loadAsset(rt->materialPath());
    const MaterialComponent* mc = tileGroundEntityMaterial(live);
    const uint64_t key = tileGroundKey(m_cm, source, mc);
    if (key == 0) removeTileGround();
    if (key == 0 || key == t.failedKey) return false;
    // The season moved (rvtSeasonKey): the same page graphs, painted again.
    if (const uint32_t sk = rvtSeasonKey(live, groundGraphSource(m_cm, source)); sk != t.seasonKey)
    {
        t.seasonKey = sk;
        if (key == t.key && m_manager)
        {
            if (t.volumeLive)  m_manager->invalidateVolume(t.volume);
            if (t.pendingLive) m_manager->invalidateVolume(t.pending);
        }
    }
    if (key == t.key) return true;

    MaterialGraph g;
    MatRvtSplit split;
    MatRvtLayerViews lv;
    if (tileGroundGraph(m_cm, source, mc, g))
    {
        split = matSplitRvt(g);
        if (split.hasRvtNodes && split.ok()) lv = matRvtLayerViews(split, kAutoLandscapeRvtName);
    }
    if (!lv.ok)
    {
        // Not an RVT material (or one that cannot be cut): the ground is drawn with the material itself, as without this driver.
        HE_LOG_INFO(Scene, "RvtLandscape: the tile ground's material writes no virtual texture; it is computed in place");
        removeTileGround();
        t.failedKey = key;
        return false;
    }
    const char* names[3] = { "TileRvtBaseColor", "TileRvtNormal", "TileRvtSurface" };
    const auto put = [&](HE::UUID& id, const char* name, const MaterialGraph& graph) {
        MaterialAsset a;
        a.type = HE::AssetType::Material;
        a.name = name;
        a.nodeGraphJson = materialGraphToJson(graph);
        const bool fresh = id == HE::UUID{} || !m_cm.getMaterial(id);
        if (fresh) { id = m_cm.registerMaterial(std::move(a)); ++m_materialsRegistered; }
        else       m_cm.replaceMaterial(id, std::move(a));
        m_cm.regenerateMaterialFromGraph(id);
        if (!fresh) m_renderer.InvalidateMaterial(id);
    };
    for (int v = 0; v < 3; ++v) { put(t.view[v], names[v], lv.view[v]); t.seen[v] = false; }
    put(t.consumer, "TileRvtConsumer", split.live);
    put(t.far_.consumer, "TileRvtConsumerFar", split.live);   // the second tier: the same graph, its own table and volume vectors
    // What the far image is baked from: the material's FINAL base colour, unlit, the live part after the Read node included: the
    // painted Snow layer and the height snow lie there too. (The weather's part of it, snow cover, wetness, puddles, is zeroed for the
    // picture: renderTileGroundImage.) The graph without its RVT pair, its Output's Base Color fed into one more Write node, cut like
    // any page; without a link there (a constant colour) the base colour view stands in.
    {
        MaterialGraph full = matInlineRvt(g);
        int outId = 0;
        for (const MatGraphNode& n : full.nodes)
            if (n.type == MatNodeType::Output) { outId = n.id; break; }
        const auto link = std::find_if(full.links.begin(), full.links.end(),
                                       [&](const MatGraphLink& l) { return l.dstNode == outId && l.dstPin == 0; });
        MatRvtLayerViews fv;
        if (outId != 0 && link != full.links.end())
        {
            const MatGraphLink src = *link;
            const int w = full.addNode(MatNodeType::RvtWrite);
            full.findNode(w)->s = kFarBakeRvtName;
            full.connect(src.srcNode, src.srcPin, w, kRvtWriteBaseColorPin);
            fv = matRvtLayerViews(matSplitRvt(full), kFarBakeRvtName);
        }
        if (fv.ok) { put(t.farView, "TileFarBakeBaseColor", fv.view[0]); t.farSeen = false; }
        else t.farView = HE::UUID{};
    }
    t.key = key;
    t.failedKey = 0;
    t.writtenVolume = 0xFFFF;   // the new consumer asset has the graph's defaults in its volume vectors
    t.far_.writtenVolume = 0xFFFF;
    if (m_manager)
    {
        if (t.volumeLive)  m_manager->invalidateVolume(t.volume);
        if (t.pendingLive) m_manager->invalidateVolume(t.pending);
        if (t.far_.volumeLive) m_manager->invalidateVolume(t.far_.volume);
    }
    return true;
}

void RvtLandscape::tileGroundVolumes(HorizonWorld& live, const glm::dvec2& camAbs, FrameStats& st)
{
    TileGround& t = m_tiles;
    const HE::LandscapeRuntime* rt = live.landscapeRuntime();
    if (!rt || !m_manager) return;

    rvt::VolumeDesc vd;
    vd.finestMetersPerTexel = m_settings.metersPerTexel;
    // The table is capped at 2048 pages a side (RvtLookup.h, rvtFeedbackKey): a world that fits is one volume for good; a larger
    // one gets the largest square, around the camera, on a grid of a quarter of its edge.
    const glm::dvec2 world = rt->worldSizeM();
    const double side = std::max(world.x, world.y);
    const double maxSide = 2048.0 * double(vd.pageSize) * double(vd.finestMetersPerTexel);
    const bool whole = side <= maxSide;
    vd.sizeM = float(whole ? side : maxSide);
    const double extent = double(rvt::VolumeLayout(vd).extentM());
    const auto anchorFor = [&](const glm::dvec2& c) {
        if (whole) return glm::dvec2(0.0);
        const double grid = extent * 0.25;
        return glm::dvec2(std::floor((c.x - extent * 0.5) / grid + 0.5) * grid, std::floor((c.y - extent * 0.5) / grid + 0.5) * grid);
    };
    const auto add = [&](uint16_t& id) {
        id = m_manager->addVolume(vd);   // origin (0, 0): the manager counts from the anchor
        if (static_cast<uint32_t>(m_manager->layout(id).physicalPageSize()) == m_pagePx) return true;
        m_manager->removeVolume(id);
        return false;
    };
    if (t.volumeLive && std::abs(double(m_manager->layout(t.volume).extentM()) - extent) > 1e-3)
        removeTileGround();   // another world or texel size
    if (!t.volumeLive)
    {
        if (!add(t.volume)) return;
        t.volumeLive = true;
        t.anchor = anchorFor(camAbs);
        t.updated = t.filled = false;
        t.uploadedVersion = ~0ull;
        ++st.attaches;
    }
    else if (!whole && !t.pendingLive)
    {
        const glm::dvec2 d = glm::abs(camAbs - (t.anchor + glm::dvec2(extent * 0.5)));
        // The square moves with the camera, its pages along (RvtManager::moveVolume): the anchors lie on a grid of a quarter of
        // the edge, a whole number of pages. A successor volume filled from scratch next to the old one (below, the fallback)
        // wanted ~600 pages more while the camera flew on: over the 100 km Catania it was complete 200 frames later, and the
        // ground ahead, outside the old square, ran the whole landscape material meanwhile (G-buffer 14 -> 25 ms).
        const glm::dvec2 next = anchorFor(camAbs);
        const glm::dvec2 movePages = (next - t.anchor) / (extent / double(m_manager->layout(t.volume).pagesPerSide(0)));
        const glm::dvec2 step = glm::round(movePages);
        if (std::max(d.x, d.y) > extent * 0.25 && glm::all(glm::lessThan(glm::abs(movePages - step), glm::dvec2(1e-3))))
        {
            t.volume = m_manager->moveVolume(t.volume, glm::ivec2(step));
            t.anchor = next;
            t.uploadedVersion = ~0ull;
            ++st.detaches;
        }
        else if (std::max(d.x, d.y) > extent * 0.25 && add(t.pending))
        {
            t.pendingLive = true;
            t.pendingUpdated = false;
            t.pendingAnchor = anchorFor(camAbs);
        }
    }

    m_tileCam = camAbs;
    // The second tier: only for a world the fine volume does not hold, on a backend that reads it. Its texel is the fine one's
    // times the smallest power of two whose square reaches the load radius from any quarter the camera can stand in.
    static const bool farOn = [] { const char* e = std::getenv("HE_RVT_FAR_TIER"); return !(e && *e == '0'); }();
    TileGround::Far& f = t.far_;
    const bool wantFar = farOn && !whole && t.volumeLive && m_renderer.GetCapabilities().landscapeRvtFarTier;
    if (f.volumeLive && !wantFar)
    {
        m_manager->removeVolume(f.volume);
        m_renderer.SetRvtTileGroundFar(HE::UUID{}, glm::dvec2(0.0), glm::dvec2(0.0));
        f.volumeLive = f.updated = f.filled = f.swapOn = false;
    }
    if (wantFar)
    {
        rvt::VolumeDesc fd = vd;
        const double reach = std::max(1000.0, double(rt->config().store.loadRadius));
        double texel = double(vd.finestMetersPerTexel);
        while (2048.0 * double(fd.pageSize) * texel * 0.25 < reach && texel < 4.0) texel *= 2.0;
        const double farMax = 2048.0 * double(fd.pageSize) * texel;
        const bool farWhole = side <= farMax;
        fd.finestMetersPerTexel = float(texel);
        fd.sizeM = float(farWhole ? side : farMax);
        const double farExtent = double(rvt::VolumeLayout(fd).extentM());
        const auto farAnchor = [&](const glm::dvec2& c) {
            if (farWhole) return glm::dvec2(0.0);
            const double grid = farExtent * 0.25;
            return glm::dvec2(std::floor((c.x - farExtent * 0.5) / grid + 0.5) * grid, std::floor((c.y - farExtent * 0.5) / grid + 0.5) * grid);
        };
        if (f.volumeLive && (std::abs(double(m_manager->layout(f.volume).extentM()) - farExtent) > 1e-3 || std::abs(double(f.texelM) - texel) > 1e-9))
        {
            m_manager->removeVolume(f.volume);   // another world, load radius or texel size
            f.volumeLive = false;
        }
        if (!f.volumeLive)
        {
            f.volume = m_manager->addVolume(fd);
            if (static_cast<uint32_t>(m_manager->layout(f.volume).physicalPageSize()) == m_pagePx)
            {
                f.volumeLive = true;
                f.anchor = farAnchor(camAbs);
                f.texelM = float(texel);
                f.updated = f.filled = false;
                f.uploadedVersion = ~0ull;
                ++st.attaches;
            }
            else m_manager->removeVolume(f.volume);
        }
        else if (!farWhole)
        {
            const glm::dvec2 d = glm::abs(camAbs - (f.anchor + glm::dvec2(farExtent * 0.5)));
            const glm::dvec2 next = farAnchor(camAbs);
            const glm::dvec2 step = glm::round((next - f.anchor) / (farExtent / double(m_manager->layout(f.volume).pagesPerSide(0))));
            if (std::max(d.x, d.y) > farExtent * 0.25 && (step.x != 0.0 || step.y != 0.0))
            {
                f.volume = m_manager->moveVolume(f.volume, glm::ivec2(step));   // the anchors' grid is a whole number of pages
                f.anchor = next;
                f.uploadedVersion = ~0ull;
                ++st.detaches;
            }
        }
    }

    // What the pages were painted from changed under these tiles (streamed in, edited).
    std::vector<LandscapeTileKey> changed;
    rt->takeChangedTiles(changed);
    const double tileM = rt->quadtree().tileM > 0.0f ? double(rt->quadtree().tileM) : 0.0;
    uint32_t stale = 0;
    for (const LandscapeTileKey& k : changed)
    {
        const glm::dvec2 mn(k.x * tileM, k.z * tileM), mx(mn + glm::dvec2(tileM));
        if (t.volumeLive)  stale += m_manager->invalidateRect(t.volume, glm::vec2(mn - t.anchor), glm::vec2(mx - t.anchor));
        if (t.pendingLive) m_manager->invalidateRect(t.pending, glm::vec2(mn - t.pendingAnchor), glm::vec2(mx - t.pendingAnchor));
        if (f.volumeLive)  m_manager->invalidateRect(f.volume, glm::vec2(mn - f.anchor), glm::vec2(mx - f.anchor));
    }
    st.pagesStale += stale;
}

void RvtLandscape::tileGroundViews(const glm::dvec2& camAbs, std::vector<rvt::VolumeView>& views)
{
    TileGround& t = m_tiles;
    if (!t.volumeLive || !m_manager) return;
    const float nearR = m_settings.nearRadiusM * std::min(1.0f, m_settings.metersPerTexel / 0.25f);
    const float band0 = std::max(nearR, nativeNearRadius());
    const rvt::VolumeLayout& L = m_manager->layout(t.volume);
    const auto make = [&](uint16_t vol, const glm::dvec2& anchor) {
        rvt::ViewDesc view;
        view.cameraXZ = glm::vec2(camAbs - anchor);
        view.nearRadiusM = nearR;
        const rvt::VolumeLayout& T = m_manager->layout(vol);
        // The shown volume's feedback, also for its successor: the same ground is wanted there, at the same detail.
        for (const auto& f : m_feedback)   // rvtFeedbackKey: volume 5 | mip 5 | x 11 | y 11
        {
            if ((f.first >> 27) != t.volume) continue;
            int mip = int((f.first >> 22) & 31u), x = int((f.first >> 11) & 2047u), y = int(f.first & 2047u);
            if (mip >= L.mipCount() || x >= L.pagesPerSide(mip) || y >= L.pagesPerSide(mip)) continue;
            glm::vec2 mn, mx;
            L.pageRect(mip, x, y, mn, mx, false);
            const glm::vec2 c = glm::vec2(glm::dvec2((mn + mx) * 0.5f) + t.anchor - anchor);   // in the target volume
            const float d = std::max(std::abs(c.x - view.cameraXZ.x), std::abs(c.y - view.cameraXZ.y));
            mip = std::min(mip, T.mipCount() - 1);
            while (mip + 1 < T.mipCount() && d > band0 * float(1 << mip)) ++mip;
            if (c.x < 0.0f || c.y < 0.0f || c.x >= T.extentM() || c.y >= T.extentM()) continue;
            T.pageAt(mip, c, x, y);
            view.requested.push_back({ vol, uint8_t(mip), uint16_t(x), uint16_t(y) });
            view.requestedAge.push_back(feedbackAge(f.second));
        }
        views.push_back({ vol, std::move(view) });
    };
    make(t.volume, t.anchor);
    t.updated = true;
    if (t.pendingLive) { make(t.pending, t.pendingAnchor); t.pendingUpdated = true; }
    // The second tier: what ITS consumer's pixels reported, within its own bands (a mip-0 texel of it is `ratio` fine ones, so
    // a pixel can show it `ratio` times as far out). No camera square to speak of: the ground around the camera is the fine tier's.
    if (t.far_.volumeLive)
    {
        const TileGround::Far& f = t.far_;
        const rvt::VolumeLayout& F = m_manager->layout(f.volume);
        const float ratio = F.desc().finestMetersPerTexel / std::max(1e-6f, L.desc().finestMetersPerTexel);
        rvt::ViewDesc view;
        view.cameraXZ = glm::vec2(camAbs - f.anchor);
        view.nearRadiusM = F.pageMeters(0) * 0.5f;
        for (const auto& fb : m_feedback)
        {
            if ((fb.first >> 27) != f.volume) continue;
            int mip = int((fb.first >> 22) & 31u), x = int((fb.first >> 11) & 2047u), y = int(fb.first & 2047u);
            if (mip >= F.mipCount() || x >= F.pagesPerSide(mip) || y >= F.pagesPerSide(mip)) continue;
            glm::vec2 mn, mx;
            F.pageRect(mip, x, y, mn, mx, false);
            const glm::vec2 c = (mn + mx) * 0.5f;
            const float d = std::max(std::abs(c.x - view.cameraXZ.x), std::abs(c.y - view.cameraXZ.y));
            while (mip + 1 < F.mipCount() && d > band0 * ratio * float(1 << mip)) { ++mip; x >>= 1; y >>= 1; }
            view.requested.push_back({ f.volume, uint8_t(mip), uint16_t(x), uint16_t(y) });
            view.requestedAge.push_back(feedbackAge(fb.second));
        }
        views.push_back({ f.volume, std::move(view) });
        t.far_.updated = true;
    }
}

uint32_t RvtLandscape::paintTileGround(HorizonWorld& live, uint16_t volume, const std::vector<rvt::PageRender>& pages)
{
    TileGround& t = m_tiles;
    const HE::LandscapeRuntime* rt = live.landscapeRuntime();
    if (!rt || pages.empty()) return 0;
    const glm::dvec2 anchor = (t.far_.volumeLive && volume == t.far_.volume) ? t.far_.anchor
                            : (t.pendingLive && volume == t.pending) ? t.pendingAnchor : t.anchor;
    // An empty world at the live one's floating origin: the page camera sees the ground (the renderer's landscape provider, which
    // is the live runtime's) and nothing that stands on it; the materials' World Position is the live one's.
    if (!t.scratch) t.scratch = std::make_shared<HorizonWorld>();
    const glm::dvec3 origin = live.origin();
    t.scratch->setOrigin(origin);
    m_renderer.SetWorld(t.scratch.get());
    const float topY = float(double(rt->config().heightMinM) + double(rt->config().heightScaleM) - origin.y) + 10.0f;
    const float depth = rt->config().heightScaleM + 40.0f;
    uint32_t painted = 0;
    std::vector<uint8_t> none;
    for (const rvt::PageRender& p : pages)
    {
        const glm::dvec2 c = glm::dvec2((p.rectMin + p.rectMax) * 0.5f) + anchor;
        EditorCameraOverride cam;
        cam.active          = true;
        cam.orthographic    = true;
        cam.rawOutput       = true;
        cam.editorIcons     = false;
        cam.orthoHalfHeight = (p.rectMax.y - p.rectMin.y) * 0.5f;
        const glm::vec3 eye(float(c.x - origin.x), topY, float(c.y - origin.z));
        cam.position  = eye;
        cam.view      = glm::lookAt(eye, eye + glm::vec3(0.0f, -1.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
        cam.nearPlane = 0.1f;
        cam.farPlane  = depth;
        cam.rvtSlot   = int(p.slot);
        cam.rvtTileGround = true;
        bool ok = true;
        for (int v = 0; v < 3 && ok; ++v)
        {
            if (!(p.layers & (1u << v))) continue;
            cam.rawSrgb = v == 0;
            cam.rvtLayer = v;
            cam.rvtMaterial = t.view[v];
            if (!t.seen[v]) { m_renderer.InvalidateMaterial(t.view[v]); t.seen[v] = true; }
            ok = m_renderer.RenderSceneImage(cam, m_pagePx, m_pagePx, none);
        }
        if (ok) ++painted;
    }
    m_renderer.SetWorld(&live);
    return painted;
}

bool RvtLandscape::renderTileGroundImage(HorizonWorld& live, const glm::dvec2& minAbs, const glm::dvec2& maxAbs, uint32_t px,
                                         std::vector<uint8_t>& rgba)
{
    TileGround& t = m_tiles;
    const HE::LandscapeRuntime* rt = live.landscapeRuntime();
    rgba.clear();
    if (!rt || t.key == 0 || t.view[0] == HE::UUID{} || px == 0 || !m_renderer.GetCapabilities().landscapeGroundImage) return false;
    // The page camera of paintTileGround over the rectangle, the base colour view read back instead of written into the pool.
    if (!t.scratch) t.scratch = std::make_shared<HorizonWorld>();
    const glm::dvec3 origin = live.origin();
    t.scratch->setOrigin(origin);
    m_renderer.SetWorld(t.scratch.get());
    const glm::dvec2 c = (minAbs + maxAbs) * 0.5;
    EditorCameraOverride cam;
    cam.active          = true;
    cam.orthographic    = true;
    cam.rawOutput       = true;
    cam.rawSrgb         = true;
    cam.editorIcons     = false;
    cam.orthoHalfHeight = float((maxAbs.y - minAbs.y) * 0.5);
    const glm::vec3 eye(float(c.x - origin.x), float(double(rt->config().heightMinM) + double(rt->config().heightScaleM) - origin.y) + 10.0f,
                        float(c.y - origin.z));
    cam.position      = eye;
    cam.view          = glm::lookAt(eye, eye + glm::vec3(0.0f, -1.0f, 0.0f), glm::vec3(0.0f, 0.0f, -1.0f));
    cam.nearPlane     = 0.1f;
    cam.farPlane      = rt->config().heightScaleM + 40.0f;
    cam.rvtSlot       = -1;
    cam.rvtTileGround = true;
    cam.rvtLayer      = 0;
    // The final base colour (live part included), else the page's.
    const bool full = t.farView != HE::UUID{};
    cam.rvtMaterial   = full ? t.farView : t.view[0];
    bool& seen = full ? t.farSeen : t.seen[0];
    if (!seen) { m_renderer.InvalidateMaterial(cam.rvtMaterial); seen = true; }
    // Only what stays: the painted layers and the height snow. The weather's snow cover, wetness and puddles are live (the far
    // image's shader lays the snow cover on again, as a colour), so the picture is taken under a dry, snowless sky.
    const EnvironmentSettings weather = m_renderer.GetEnvironment();
    EnvironmentSettings dry = weather;
    dry.wetness = dry.snowAmount = dry.snowCover = dry.puddleAmount = 0.0f;
    // And in summer (Thema 330): the season is live too, the far image's shader recolours the ground by it (heLsFarSeason).
    dry.season = 1.0f;
    m_renderer.SetEnvironmentSettings(dry);
    const bool ok = m_renderer.RenderSceneImage(cam, px, px, rgba) && rgba.size() == size_t(px) * px * 4;
    m_renderer.SetEnvironmentSettings(weather);
    m_renderer.SetWorld(&live);
    if (!ok) rgba.clear();
    return ok;
}

// A tier's page table to the renderer. The renderer holds this volume's table already (`known`): only the subtrees that
// changed since are named (RvtManager::takeTableRoots, IRenderer::UpdateRvtPageTable), and nothing is copied here. Otherwise,
// or on a backend that takes no part of a table, or for the debug view (its stale marks are laid over a copy): all of it.
// The roots are taken either way, so a failed upload cannot be retried with them: it forgets what the renderer holds
// (uploadedVersion = ~0ull) and the retry sends the whole table.
bool RvtLandscape::giveTileTable(uint16_t volume, const HE::UUID& consumer, uint64_t& uploadedVersion, uint64_t version)
{
    const bool known = uploadedVersion != ~0ull;
    const int mipCount = m_manager->layout(volume).mipCount();
    std::vector<rvt::RvtManager::TableRoot> roots;
    const bool listed = m_manager->takeTableRoots(volume, roots);   // taken either way: the next list starts here
    if (known && listed && !m_debugView)
    {
        std::vector<const std::vector<uint32_t>*> mips;
        std::vector<IRenderer::RvtTableRoot> rr;
        rr.reserve(roots.size());
        for (int m = 0; m < mipCount; ++m) mips.push_back(&m_manager->pageTableRef(volume, m));
        for (const auto& r : roots) rr.push_back({ r.mip, r.x, r.y });
        if (m_renderer.UpdateRvtPageTable(consumer, mips, rr)) { uploadedVersion = version; return true; }
    }
    std::vector<std::vector<uint32_t>> mips;
    for (int m = 0; m < mipCount; ++m) mips.push_back(m_manager->pageTable(volume, m, m_debugView));
    const bool ok = m_renderer.SetRvtPageTable(consumer, mips);
    uploadedVersion = ok ? version : ~0ull;
    return ok;
}

void RvtLandscape::tileGroundTables(HorizonWorld& live, FrameStats& st)
{
    TileGround& t = m_tiles;
    if (!t.volumeLive || !m_manager) return;
    // The successor is complete: it becomes the volume in one step (table, volume vectors, rectangle), the old pages go.
    if (t.pendingLive && t.pendingUpdated && m_manager->missing(t.pending) == 0)
    {
        m_manager->removeVolume(t.volume);
        t.volume = t.pending;
        t.anchor = t.pendingAnchor;
        t.pendingLive = false;
        t.uploadedVersion = ~0ull;
        ++st.detaches;
    }
    const uint64_t tv = m_manager->tableVersion(t.volume) + (m_debugView ? ((m_manager->dirtyVersion() + 1) << 40) : 0ull);
    if (tv != t.uploadedVersion && giveTileTable(t.volume, t.consumer, t.uploadedVersion, tv)) ++st.tablesUploaded;
    if (!t.filled && t.updated && t.uploadedVersion == tv && m_manager->missing(t.volume) == 0) t.filled = true;

    // The consumer's volume vectors (RvtSplit.h, matRvtVolumeParamName). A is relative to the floating origin, like the position
    // the lookup is given (vWorldPos), so it follows a move of either.
    const rvt::VolumeLayout& l = m_manager->layout(t.volume);
    const glm::dvec2 rel = t.anchor - glm::dvec2(live.origin().x, live.origin().z);
    if (rel != t.writtenAt || t.writtenVolume != t.volume)
        if (MaterialAsset* ma = m_cm.getMaterialMutable(t.consumer))
        {
            const rvt::VolumeDesc& d = l.desc();
            const float a[4] = { float(rel.x), float(rel.y), l.extentM(), l.texelMeters(0) };
            const float b[4] = { float(d.pageSize), float(d.border) + 256.0f * float(t.volume), float(l.pagesPerSide(0)), float(l.mipCount()) };
            const auto put = [&](const std::string& name, const float* v) {
                const auto it = std::find(ma->graphParamNames.begin(), ma->graphParamNames.end(), name);
                if (it == ma->graphParamNames.end()) return;
                const size_t slot = static_cast<size_t>(it - ma->graphParamNames.begin());
                if (ma->shaderParamData.size() < slot * 4 + 4) ma->shaderParamData.resize(slot * 4 + 4, 0.0f);
                for (size_t c = 0; c < 4; ++c) ma->shaderParamData[slot * 4 + c] = v[c];
            };
            put(matRvtVolumeParamName(kAutoLandscapeRvtName, 'A'), a);
            put(matRvtVolumeParamName(kAutoLandscapeRvtName, 'B'), b);
            t.writtenAt = rel;
            t.writtenVolume = t.volume;
        }

    const bool want = t.filled && !m_paused;
    const glm::dvec2 mx = t.anchor + glm::dvec2(double(l.extentM()));
    // The native near view: its own setting, off by default; HE_RVT_NATIVE_NEAR=0 / 1 over it, as for the single landscape.
    static const int envNear = [] { const char* v = std::getenv("HE_RVT_NATIVE_NEAR"); return (v && *v) ? (*v == '0' ? 0 : 1) : -1; }();
    const bool nativeNear = envNear >= 0 ? envNear == 1 : m_settings.tileNativeNear;
    m_renderer.SetRvtTileGround(want ? t.consumer : HE::UUID{}, t.anchor, mx, nativeNear ? nativeNearRadius() : 0.0f);
    t.swapOn = want;
    if (want) ++st.activeSegments;

    // ── The second tier: its table, its consumer's volume vectors, its rectangle ──
    TileGround::Far& f = t.far_;
    if (!f.volumeLive)
    {
        if (f.swapOn) { m_renderer.SetRvtTileGroundFar(HE::UUID{}, glm::dvec2(0.0), glm::dvec2(0.0)); f.swapOn = false; }
        if (const HE::LandscapeRuntime* lr = live.landscapeRuntime())
            lr->setTierRects(want ? glm::dvec4(t.anchor.x, t.anchor.y, mx.x, mx.y) : glm::dvec4(0.0), glm::dvec4(0.0));
        return;
    }
    const uint64_t fv = m_manager->tableVersion(f.volume) + (m_debugView ? ((m_manager->dirtyVersion() + 1) << 40) : 0ull);
    if (fv != f.uploadedVersion && giveTileTable(f.volume, f.consumer, f.uploadedVersion, fv)) ++st.tablesUploaded;
    if (!f.filled && f.updated && f.uploadedVersion == fv && m_manager->missing(f.volume) == 0) f.filled = true;
    const rvt::VolumeLayout& fl = m_manager->layout(f.volume);
    const glm::dvec2 frel = f.anchor - glm::dvec2(live.origin().x, live.origin().z);
    if (frel != f.writtenAt || f.writtenVolume != f.volume)
        if (MaterialAsset* ma = m_cm.getMaterialMutable(f.consumer))
        {
            const rvt::VolumeDesc& d = fl.desc();
            const float a[4] = { float(frel.x), float(frel.y), fl.extentM(), fl.texelMeters(0) };
            const float b[4] = { float(d.pageSize), float(d.border) + 256.0f * float(f.volume), float(fl.pagesPerSide(0)), float(fl.mipCount()) };
            const auto put = [&](const std::string& name, const float* v) {
                const auto it = std::find(ma->graphParamNames.begin(), ma->graphParamNames.end(), name);
                if (it == ma->graphParamNames.end()) return;
                const size_t slot = static_cast<size_t>(it - ma->graphParamNames.begin());
                if (ma->shaderParamData.size() < slot * 4 + 4) ma->shaderParamData.resize(slot * 4 + 4, 0.0f);
                for (size_t c = 0; c < 4; ++c) ma->shaderParamData[slot * 4 + c] = v[c];
            };
            put(matRvtVolumeParamName(kAutoLandscapeRvtName, 'A'), a);
            put(matRvtVolumeParamName(kAutoLandscapeRvtName, 'B'), b);
            f.writtenAt = frel;
            f.writtenVolume = f.volume;
        }
    // Drawn from its pages as far as tiles can be in memory: the volume's square, cut to the store's KEEP radius around the
    // camera. It used to stop at three quarters of the load radius, and between there and the atlas's edge every pixel ran
    // the whole material (2.75 of 9 ms from 2 km up, topic 355). A fragment whose tile is not in the atlas takes the far image
    // before it reads a page (heLsFar), so a page over such ground is not looked at; a tile that arrives marks its pages stale
    // (invalidateRect above). HE_RVT_FAR_REACH=<factor of the load radius>: the A/B (0.75 = as it was).
    // Only once the fine tier is on: the two switch together.
    const bool wantFar = want && f.filled;
    const HE::LandscapeRuntime* rt = live.landscapeRuntime();
    static const double reachEnv = [] { const char* e = std::getenv("HE_RVT_FAR_REACH"); return e && *e ? std::atof(e) : 0.0; }();
    const double reach = rt ? double(rt->config().store.loadRadius) * (reachEnv > 0.0 ? reachEnv : double(std::max(1.0f, rt->config().store.keepFactor))) : 0.0;
    const glm::dvec2 cam = m_tileCam;
    const glm::dvec2 fmn = glm::max(f.anchor, cam - glm::dvec2(reach)), fmx = glm::min(f.anchor + glm::dvec2(double(fl.extentM())), cam + glm::dvec2(reach));
    m_renderer.SetRvtTileGroundFar(wantFar ? f.consumer : HE::UUID{}, fmn, fmx);
    f.swapOn = wantFar;
    // The selection splits a flat node along the tiers' edges (LandscapeRuntime::setTierRects), so no patch is lost to a tier.
    if (rt) rt->setTierRects(want ? glm::dvec4(t.anchor.x, t.anchor.y, mx.x, mx.y) : glm::dvec4(0.0), wantFar ? glm::dvec4(fmn.x, fmn.y, fmx.x, fmx.y) : glm::dvec4(0.0));
}

void RvtLandscape::removeTileGround()
{
    TileGround& t = m_tiles;
    if (!t.volumeLive && !t.pendingLive && !t.swapOn && !t.far_.volumeLive && !t.far_.swapOn) return;
    m_renderer.SetRvtTileGround(HE::UUID{}, glm::dvec2(0.0), glm::dvec2(0.0));
    m_renderer.SetRvtTileGroundFar(HE::UUID{}, glm::dvec2(0.0), glm::dvec2(0.0));
    if (t.consumer != HE::UUID{}) m_renderer.ReleaseRvtConsumer(t.consumer);
    if (t.far_.consumer != HE::UUID{}) m_renderer.ReleaseRvtConsumer(t.far_.consumer);
    if (m_manager)
    {
        if (t.volumeLive)  m_manager->removeVolume(t.volume);
        if (t.pendingLive) m_manager->removeVolume(t.pending);
        if (t.far_.volumeLive) m_manager->removeVolume(t.far_.volume);
    }
    t.far_.volumeLive = t.far_.updated = t.far_.filled = t.far_.swapOn = false;
    t.far_.uploadedVersion = ~0ull;
    t.far_.writtenVolume = 0xFFFF;
    t.volumeLive = t.pendingLive = t.updated = t.pendingUpdated = t.filled = t.swapOn = false;
    t.uploadedVersion = ~0ull;
    t.writtenVolume = 0xFFFF;
}

} // namespace HE::landscape
