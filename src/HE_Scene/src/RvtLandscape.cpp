#include <HorizonScene/RvtLandscape.h>
#include <HorizonScene/HorizonWorld.h>
#include <HorizonScene/LandscapeHlodBaker.h>
#include <HorizonScene/RvtProducer.h>
#include <HorizonScene/RvtBaseBake.h>
#include <HorizonScene/TransformHierarchy.h>
#include <HorizonScene/Components/MaterialComponent.h>
#include <HorizonScene/Components/TerrainChunkComponent.h>
#include <HorizonScene/Components/TerrainComponent.h>
#include <ContentManager/ContentManager.h>
#include <Diagnostics/Log.h>
#include <Diagnostics/Profiler.h>
#include <MaterialGraph/AutoLandscapeMaterial.h>
#include <MaterialGraph/MaterialGraph.h>
#include <MaterialGraph/RvtLookup.h>
#include <MaterialGraph/RvtSplit.h>
#include <Renderer/IRenderer.h>
#include <Project/ProjectSettings.h>   // ProjectRvtSettings
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <functional>
#include <set>
#include <vector>

namespace HE::landscape
{
namespace
{
    // The consumer material for one volume: a lit graph whose colour, normal, AO and roughness come from the RvtSample node.
    // The volume's two parameter vectors are baked in as the defaults of two Param Vector4 nodes.
    std::string consumerGraphJson(const rvt::VolumeLayout& l, uint16_t volume)
    {
        using HE::MatNodeType;
        const rvt::VolumeDesc& d = l.desc();
        HE::MaterialGraph g;
        const int out = g.addNode(MatNodeType::Output);                     // lit
        const int pa  = g.addNode(MatNodeType::ParamVec4); g.findNode(pa)->s = "RvtVolumeA";
        const int pb  = g.addNode(MatNodeType::ParamVec4); g.findNode(pb)->s = "RvtVolumeB";
        const int rv  = g.addNode(MatNodeType::RvtSample);
        g.findNode(pa)->p[0] = d.origin.x;           g.findNode(pa)->p[1] = d.origin.y;
        g.findNode(pa)->p[2] = l.extentM();          g.findNode(pa)->p[3] = l.texelMeters(0);
        // B.y = border + 256 * volume: the lookup's feedback reports the volume with the page (RvtLookup.h, rvtFeedbackKey).
        g.findNode(pb)->p[0] = float(d.pageSize);    g.findNode(pb)->p[1] = float(d.border) + 256.0f * float(volume);
        g.findNode(pb)->p[2] = float(l.pagesPerSide(0)); g.findNode(pb)->p[3] = float(l.mipCount());
        g.connect(pa, 0, rv, 0);
        g.connect(pb, 0, rv, 1);
        g.connect(rv, 0, out, HE::kMatOutputBaseColorPin);
        g.connect(rv, 1, out, HE::kMatOutputNormalPin);
        g.connect(rv, 2, out, HE::kMatOutputAOPin);
        g.connect(rv, 3, out, HE::kMatOutputRoughnessPin);
        return HE::materialGraphToJson(g);
    }

    template <typename T> void mix(uint64_t& h, const T& v) { h ^= std::hash<T>{}(v) + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2); }
    void mixFloats(uint64_t& h, const std::vector<float>& v) { for (float f : v) mix(h, f); mix(h, v.size()); }
    void mixStrings(uint64_t& h, const std::vector<std::string>& v) { for (const std::string& s : v) mix(h, s); mix(h, v.size()); }

    // Distance from a point to a rectangle (0 inside).
    float distToRect(glm::vec2 p, glm::vec2 mn, glm::vec2 mx)
    {
        const float dx = std::max({ mn.x - p.x, 0.0f, p.x - mx.x });
        const float dz = std::max({ mn.y - p.y, 0.0f, p.y - mx.y });
        return std::sqrt(dx * dx + dz * dz);
    }

    // Brings a scratch copy up to date with what the journal says changed in the live landscape (the journal is not cleared here).
    void syncScratch(HlodBaker& baker, const TerrainComponent& tc)
    {
        const TerrainComponent::RvtJournal& j = tc.rvtJournal;
        if (j.all) baker.syncTerrain(tc, true, glm::vec2(0.0f), glm::vec2(0.0f));
        else       baker.syncTerrain(tc, false, glm::vec2(j.minX, j.minZ), glm::vec2(j.maxX, j.maxZ));
    }
}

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

namespace
{
    uint64_t fnv(const void* p, size_t n, uint64_t h = 1469598103934665603ull)
    {
        const unsigned char* b = static_cast<const unsigned char*>(p);
        for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 1099511628211ull; }
        return h;
    }

    // A revision for an asset a page names: moves when its content does. A texture: shape plus a strided sample of the pixels
    // (a re-import with other pixels moves it, a full hash of a 4k texture every epoch would not be cheap); a function: its graph.
    uint64_t assetRevision(ContentManager& cm, const std::string& path)
    {
        const HE::UUID id = cm.loadAsset(path);
        uint64_t h = fnv(&id.hi, sizeof id.hi);
        h = fnv(&id.lo, sizeof id.lo, h);
        if (const TextureAsset* tex = cm.getTexture(id))
        {
            const uint32_t shape[5] = { tex->width, tex->height, tex->channels, tex->layers, tex->mipLevels };
            h = fnv(shape, sizeof shape, h);
            const size_t n = tex->data.size();
            h = fnv(&n, sizeof n, h);
            const size_t step = std::max<size_t>(1, n / 4096);
            for (size_t i = 0; i < n; i += step) h = fnv(&tex->data[i], 1, h);
        }
        else if (const MaterialFunctionAsset* fn = cm.getMaterialFunction(id))
            h = fnv(fn->nodeGraphJson.data(), fn->nodeGraphJson.size(), h);
        return h;
    }
}

void RvtLandscape::refreshAnalysis(HorizonWorld& live, entt::entity terrain, Segment& seg)
{
    // The graph the landscape's material (or its parent, for an instance) is made of, cut at its RVT nodes. Re-cut only when
    // the graph text changed (one hash of the text per tick); the asset revisions are re-read when the content epoch moves.
    const auto* mc = live.registry().try_get<MaterialComponent>(terrain);
    const MaterialAsset* ma = mc ? m_cm.getMaterial(mc->materialAssetId) : nullptr;
    if (!ma) { seg.analysis.reset(); seg.reads = kRvtReadsGround; return; }
    const MaterialAsset* base = ma;
    if (!ma->parentMaterialPath.empty())
    {
        const HE::UUID pid = m_cm.loadAsset(ma->parentMaterialPath);
        if (const MaterialAsset* pm = m_cm.getMaterial(pid)) base = pm;
    }
    const std::string& json = base->nodeGraphJson;
    const uint64_t key = json.empty() ? 0 : fnv(json.data(), json.size());
    if (!seg.analysis || seg.analysis->graphKey != key)
    {
        auto an = std::make_shared<Segment::Analysis>();
        an->graphKey = key;
        if (!json.empty() && materialGraphFromJson(json, an->graph))
        {
            an->split = matSplitRvt(an->graph);
            for (const std::string& p : an->split.problems)
                HE_LOG_WARN(Scene, "RvtLandscape: material graph: %s", p.c_str());
        }
        seg.analysis = an;
    }
    Segment::Analysis& an = *seg.analysis;
    if (!an.split.hasRvtNodes)
    {
        // No RVT node: the pages are built from the whole material (the Thema 333 views) and read all of the ground. The
        // (empty) analysis stays so the graph text is not parsed again every tick.
        seg.reads = kRvtReadsGround;
        return;
    }

    // Parameter values as the material system resolves them: the asset's slots, the entity's overrides on top (the export's
    // baked-base key builds the same environment through the same function, RvtBaseBake.h).
    MatRvtEnv env = rvtMaterialEnv(*ma, mc);
    env.assetRevision = an.env.assetRevision;
    env.functionReads = an.env.functionReads;

    if (an.epoch != m_cm.contentEpoch())
    {
        an.epoch = m_cm.contentEpoch();
        env.assetRevision.clear();
        env.functionReads.clear();
        std::set<std::string> done;
        for (const MatRvtPage& pg : an.split.pages)
            for (const std::string& a : matRvtPageDeps(an.graph, pg, env).assets)
            {
                if (!done.insert(a).second) continue;
                env.assetRevision[a] = assetRevision(m_cm, a);
                // What a called function reads of the ground: one level (its own nodes); a call inside it reads everything.
                const HE::UUID fid = m_cm.loadAsset(a);
                if (const MaterialFunctionAsset* fn = m_cm.getMaterialFunction(fid))
                {
                    MaterialGraph fg;
                    uint32_t r = kRvtReadsGround;
                    if (materialGraphFromJson(fn->nodeGraphJson, fg))
                    {
                        r = 0;
                        for (const MatGraphNode& n : fg.nodes)
                            r |= n.type == MatNodeType::FunctionCall ? kRvtReadsGround : matRvtNodeGroundReads(n.type);
                    }
                    env.functionReads[a] = r;
                }
            }
        an.env.assetRevision = env.assetRevision;
        an.env.functionReads = env.functionReads;
    }
    an.env.params = std::move(env.params);
    an.env.switches = std::move(env.switches);
    const MatRvtMaterialState ms = matRvtMaterialState(an.graph, an.split, an.env);
    an.state = ms.state;
    an.layer = matRvtLayerState(an.split, ms, kAutoLandscapeRvtName);
    seg.reads = ms.reads;
}

uint64_t RvtLandscape::stateHash(HorizonWorld& live, entt::entity terrain, Segment& seg, uint64_t& fullHash, uint64_t& geoHash)
{
    // Everything the three view graphs and the volume's place are built from at attach time (HlodBaker::begin): the landscape
    // material instance's parameter block, which parameters it overrides and its static switches, and the landscape's size and
    // position.
    uint64_t h = 0xCBF29CE484222325ull;
    fullHash = h;
    geoHash = h;
    const auto* mc = live.registry().try_get<MaterialComponent>(terrain);
    if (!mc) return h;
    mix(h, mc->materialAssetId.hi); mix(h, mc->materialAssetId.lo);
    for (const MaterialParamOverride& ov : mc->paramOverrides)   // the landscape's own overrides are part of the picture
    {
        mix(h, std::hash<std::string>{}(ov.name));
        for (float f : ov.value) mix(h, f);
    }
    if (const MaterialAsset* ma = m_cm.getMaterial(mc->materialAssetId))
    {
        mix(h, ma->parentMaterialPath);
        mixStrings(h, ma->graphParamNames);
        mixFloats(h, ma->shaderParamData);
        mixStrings(h, ma->instanceOverriddenParams);
        mixStrings(h, ma->instanceSwitchNames);
        for (float f : ma->instanceSwitchValues) mix(h, f);
        mix(h, ma->customShaderFragGlsl.size());
    }
    uint64_t geo = 0x9E3779B97F4A7C15ull;
    if (const auto* tc = live.registry().try_get<TerrainComponent>(terrain))
    {
        const glm::vec3 pos = HE::worldPositionOf(live, terrain);
        mix(h, tc->sizeX); mix(h, tc->sizeZ); mix(h, pos.x); mix(h, pos.z);
        mix(geo, tc->sizeX); mix(geo, tc->sizeZ); mix(geo, pos.x); mix(geo, pos.z);
        // A mixed landscape binds one shared mix material, so the group whose parameter defaults the views start from comes
        // from the terrain (HlodBaker::begin reads baseGroup), not from the material id above.
        mix(h, tc->groupMix); mix(h, tc->baseGroup);
        mix(geo, tc->groupMix); mix(geo, tc->baseGroup);
    }
    fullHash = h;
    geoHash = h;   // a material without RVT nodes: anything that moved is a reason to start over

    // RVT 2.0: a material with an RVT Write/Read pair is two programs. The pages depend on the page subgraphs' inputs and on
    // nothing else, so only those are hashed; a parameter that sits after the Read node moves `fullHash` and not this.
    refreshAnalysis(live, terrain, seg);
    if (!seg.analysis || !seg.analysis->split.hasRvtNodes) return h;
    geoHash = geo ? geo : 1;
    // (not the graph text: an edit after the Read node changes the text and no page)
    mix(geo, seg.analysis->state);
    return geo ? geo : 1;
}

uint32_t RvtLandscape::markStale(Segment& seg, uint8_t layers, FrameStats& st, const glm::vec4* rectXZ)
{
    if (!m_manager || !seg.volumeLive || layers == 0) return 0;
    const uint32_t n = rectXZ ? m_manager->invalidateRect(seg.volume, glm::vec2(rectXZ->x, rectXZ->y), glm::vec2(rectXZ->z, rectXZ->w), layers)
                              : m_manager->invalidateVolume(seg.volume, layers);
    for (int k = 0; k < 3; ++k)
        if (layers & (1u << k)) st.layersStale[k] += n;
    return n;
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

bool RvtLandscape::attach(HorizonWorld& live, entt::entity terrain, Segment& seg)
{
    if (!ensurePool()) return false;
    const auto t0 = std::chrono::steady_clock::now();
    TerrainComponent& liveTc = live.registry().get<TerrainComponent>(terrain);
    if (seg.baker && seg.attached)
    {
        // Re-attach after deactivate(): the scratch copy is from before the edits made while this segment was out of range
        // (tick() only drains the journal of live segments), so it takes them now. The fresh volume has no pages to make stale.
        if (liveTc.rvtJournal.any) syncScratch(*seg.baker, liveTc);
    }
    else
    {
        // RVT 2.0 step 6: the export's baked base, when the pak carries it for exactly this landscape (the key says the material's
        // page inputs and the ground are the ones it was taken of) and nothing ended it yet. The page graphs are then not built.
        HE::UUID bakedViews[3];
        bool useBaked = false;
        seg.bakedKey = 0;
        if (!seg.bakedOff && seg.analysis && seg.analysis->split.hasRvtNodes)
        {
            const uint64_t key = rvtBaseKey(m_cm, live, terrain);
            if (key != 0 && rvtBaseViewMaterials(m_cm, live, terrain, key, bakedViews)) { useBaked = true; seg.bakedKey = key; m_materialsRegistered += 3; }
        }
        auto baker = std::make_unique<HlodBaker>(live, m_cm, m_renderer);
        std::string why;
        if (!baker->begin(terrain, &why, /*switchRenderer=*/false, /*rvtPages=*/true, useBaked ? bakedViews : nullptr))
        {
            HE_LOG_INFO(Scene, "RvtLandscape: not attached (%s)", why.c_str());
            return false;
        }
        seg.baker = std::move(baker);
        seg.baked = useBaked;
        if (!useBaked) m_materialsRegistered += 3;   // the three view materials HlodBaker::begin registers (never unregistered)
    }
    const TerrainComponent& tc = liveTc;
    HlodChunkRect r0;
    seg.baker->chunkRect(0, 0, r0);

    rvt::VolumeDesc vd;
    vd.origin = r0.min;
    vd.sizeM = tc.sizeX;                           // the volume is a square; sizeX == sizeZ here, HlodBaker::begin refuses non-square chunks
    vd.finestMetersPerTexel = m_settings.metersPerTexel;
    // The feedback key has 11 bits a page coordinate (RvtLookup.h, rvtFeedbackKey) and the table is capped at 2048 a side: a
    // landscape too large for this texel size gets the finest texel that fits, said once.
    while (rvt::VolumeLayout(vd).pagesPerSide(0) > 2048) vd.finestMetersPerTexel *= 2.0f;
    if (vd.finestMetersPerTexel != m_settings.metersPerTexel)
        HE_LOG_WARN(Scene, "RvtLandscape: a %.0f m landscape at %.4f m per texel needs more than 2048 pages a side; it uses %.4f m",
                    vd.sizeM, m_settings.metersPerTexel, vd.finestMetersPerTexel);
    seg.volume = m_manager->addVolume(vd);
    seg.volumeLive = true;
    if (static_cast<uint32_t>(m_manager->layout(seg.volume).physicalPageSize()) != m_pagePx)
    {
        HE_LOG_WARN(Scene, "RvtLandscape: a volume with another page size than the pool's is not supported");
        m_manager->removeVolume(seg.volume);
        seg.volumeLive = false;
        return false;
    }

    if (!seg.baker->rvtLiveGraphJson().empty())
        refreshConsumer(seg);   // RVT 2.0: the material's own live part, the volume vectors in its Read node
    // A material without RVT nodes: the driver's own consumer, which has the volume's origin, extent, page counts and id baked
    // in, so a landscape that moved or was resized (the volume is rebuilt by remove()+attach() then) needs a new one; the old one
    // is already out of the renderer (deactivate) and its id is simply not used again, like every material this driver makes.
    else if (const rvt::VolumeDesc& cd = seg.consumerDesc;
             seg.consumer == HE::UUID{} || cd.origin != vd.origin || cd.sizeM != vd.sizeM ||
             cd.finestMetersPerTexel != vd.finestMetersPerTexel || seg.consumerVolume != seg.volume)
    {
        seg.consumerDesc = vd;
        seg.consumerVolume = seg.volume;
        MaterialAsset ca;
        ca.type = HE::AssetType::Material;
        ca.name = "RvtLandscapeConsumer";
        ca.nodeGraphJson = consumerGraphJson(m_manager->layout(seg.volume), seg.volume);
        seg.consumer = m_cm.registerMaterial(std::move(ca));
        m_cm.regenerateMaterialFromGraph(seg.consumer);
        m_renderer.WarmupMaterials({ seg.consumer });
        ++m_materialsRegistered;
    }
    seg.landscapeMaterial = live.registry().get<MaterialComponent>(terrain).materialAssetId;
    seg.uploadedVersion = ~0ull;
    seg.filled = false;
    seg.attached = true;
    live.registry().get<TerrainComponent>(terrain).rvtJournal.clear();   // the scratch copy was made from the ground as it is now
    HE_LOG_INFO(Scene, "RvtLandscape: segment %u attached in %.0f ms%s: %.0f m landscape, %d mips, %zu segment(s)",
                static_cast<unsigned>(entt::to_integral(terrain)),
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(),
                seg.baked ? " (pages from the export's baked base, the page graphs are not built)" : "",
                vd.sizeM, m_manager->layout(seg.volume).mipCount(), m_segments.size());
    return true;
}

void RvtLandscape::refreshConsumer(Segment& seg)
{
    const std::string& json = seg.baker ? seg.baker->rvtLiveGraphJson() : std::string();
    if (json.empty() || !m_manager || !seg.volumeLive) return;
    std::string oldGlsl;
    if (seg.consumer != HE::UUID{})
        if (const MaterialAsset* o = m_cm.getMaterial(seg.consumer)) oldGlsl = o->customShaderFragGlsl;
    MaterialAsset ca;
    ca.type = HE::AssetType::Material;
    ca.name = "RvtLandscapeConsumer";
    ca.nodeGraphJson = json;
    const bool fresh = seg.consumer == HE::UUID{};
    if (fresh) { seg.consumer = m_cm.registerMaterial(std::move(ca)); ++m_materialsRegistered; }
    else         m_cm.replaceMaterial(seg.consumer, std::move(ca));
    m_cm.regenerateMaterialFromGraph(seg.consumer);

    // The two volume vectors of the Read node are parameters the engine fills (RvtSplit.h, matRvtVolumeParamName).
    if (MaterialAsset* ma = m_cm.getMaterialMutable(seg.consumer))
    {
        const rvt::VolumeLayout& l = m_manager->layout(seg.volume);
        const rvt::VolumeDesc& d = l.desc();
        const float a[4] = { d.origin.x, d.origin.y, l.extentM(), l.texelMeters(0) };
        // B.y = border + 256 * volume: the lookup's feedback reports the volume with the page (RvtLookup.h, rvtFeedbackKey).
        const float b[4] = { float(d.pageSize), float(d.border) + 256.0f * float(seg.volume), float(l.pagesPerSide(0)), float(l.mipCount()) };
        auto put = [&](const std::string& name, const float* v) {
            const auto it = std::find(ma->graphParamNames.begin(), ma->graphParamNames.end(), name);
            if (it == ma->graphParamNames.end()) return;
            const size_t slot = static_cast<size_t>(it - ma->graphParamNames.begin());
            if (ma->shaderParamData.size() < slot * 4 + 4) ma->shaderParamData.resize(slot * 4 + 4, 0.0f);
            for (size_t c = 0; c < 4; ++c) ma->shaderParamData[slot * 4 + c] = v[c];
        };
        put(matRvtVolumeParamName(kAutoLandscapeRvtName, 'A'), a);
        put(matRvtVolumeParamName(kAutoLandscapeRvtName, 'B'), b);
    }
    // Only a changed shader text needs the renderer to build again; a parameter change reaches the draw through the block.
    const MaterialAsset* now = m_cm.getMaterial(seg.consumer);
    if (fresh || !now || now->customShaderFragGlsl != oldGlsl)
    {
        if (!fresh) m_renderer.InvalidateMaterial(seg.consumer);
        m_renderer.WarmupMaterials({ seg.consumer });
    }
}

void RvtLandscape::refreshFallback(HorizonWorld& live, entt::entity terrain, Segment& seg, uint64_t liveHash)
{
    if (!seg.analysis || !seg.analysis->split.hasRvtNodes) return;
    if (seg.fallback != HE::UUID{} && seg.fallbackHash == liveHash) return;
    const auto* mc = live.registry().try_get<MaterialComponent>(terrain);
    if (!mc) return;
    const Segment::Analysis& an = *seg.analysis;
    // The whole material as RVT off draws it, with the values the landscape resolves (the asset's slots, the entity's overrides).
    MaterialGraph g = matInlineRvt(an.graph);
    for (MatGraphNode& n : g.nodes)
    {
        if (n.type == MatNodeType::ParamFloat || n.type == MatNodeType::ParamColor || n.type == MatNodeType::ParamVec4
            || n.type == MatNodeType::ParamVec2 || n.type == MatNodeType::ParamBool)
        {
            if (const auto it = an.env.params.find(n.s); it != an.env.params.end())
                for (size_t c = 0; c < 4; ++c) n.p[c] = it->second[c];
        }
        else if (n.type == MatNodeType::StaticSwitch)
        {
            if (const auto it = an.env.switches.find(n.s); it != an.env.switches.end()) n.p[0] = it->second ? 1.0f : 0.0f;
        }
    }
    std::string oldGlsl;
    if (seg.fallback != HE::UUID{})
        if (const MaterialAsset* o = m_cm.getMaterial(seg.fallback)) oldGlsl = o->customShaderFragGlsl;
    MaterialAsset fa;
    fa.type = HE::AssetType::Material;
    fa.name = "RvtLandscapeFallback";
    fa.nodeGraphJson = materialGraphToJson(g);
    const bool fresh = seg.fallback == HE::UUID{};
    if (fresh) { seg.fallback = m_cm.registerMaterial(std::move(fa)); ++m_materialsRegistered; }
    else         m_cm.replaceMaterial(seg.fallback, std::move(fa));
    m_cm.regenerateMaterialFromGraph(seg.fallback);
    seg.fallbackHash = liveHash;
    seg.landscapeMaterial = mc->materialAssetId;
    const MaterialAsset* now = m_cm.getMaterial(seg.fallback);
    if (fresh || !now || now->customShaderFragGlsl != oldGlsl)
    {
        if (!fresh) m_renderer.InvalidateMaterial(seg.fallback);
        m_renderer.WarmupMaterials({ seg.fallback });
    }
}

void RvtLandscape::applySwap(entt::entity terrain, Segment& seg, bool pages)
{
    const uint32_t id = static_cast<uint32_t>(entt::to_integral(terrain));
    if (pages)
    {
        m_renderer.SetRvtLandscape(id, seg.landscapeMaterial, seg.consumer);
        seg.fallbackOn = false;
    }
    else if (seg.fallback != HE::UUID{})
    {
        m_renderer.SetRvtLandscape(id, seg.landscapeMaterial, seg.fallback);
        seg.fallbackOn = true;
    }
    else
    {
        m_renderer.SetRvtLandscape(id, HE::UUID{}, HE::UUID{});
        seg.fallbackOn = false;
    }
}

void RvtLandscape::deactivate(entt::entity terrain, Segment& seg)
{
    // Out of range: the pages and the table go (they are the memory); the scratch copy and the materials stay, so a camera that
    // walks over the border back and forth builds nothing and registers nothing.
    applySwap(terrain, seg, false);
    if (!seg.nearChunks.empty()) m_renderer.SetRvtNearChunks(static_cast<uint32_t>(entt::to_integral(terrain)), {});
    seg.nearChunks.clear();
    // the renderer's entry too: the entity id may come back as another landscape, one without RVT nodes
    if (seg.nearWhole != HE::UUID{}) m_renderer.SetRvtNearMaterial(static_cast<uint32_t>(entt::to_integral(terrain)), HE::UUID{});
    seg.nearWhole = HE::UUID{};
    if (seg.consumer != HE::UUID{}) m_renderer.ReleaseRvtConsumer(seg.consumer);
    if (seg.volumeLive && m_manager) m_manager->removeVolume(seg.volume);
    seg.volumeLive = false;
    seg.filled = false;
    seg.swapOn = false;
    seg.uploadedVersion = ~0ull;
}

void RvtLandscape::remove(entt::entity terrain, Segment& seg)
{
    deactivate(terrain, seg);
    seg.baker.reset();
    seg.attached = false;
    seg.baked = false;
}

bool RvtLandscape::active() const
{
    for (const auto& kv : m_segments) if (kv.second.swapOn) return true;
    return m_tiles.swapOn;
}
bool RvtLandscape::active(entt::entity e) const { const auto it = m_segments.find(e); return it != m_segments.end() && it->second.swapOn; }
bool RvtLandscape::attached(entt::entity e) const { const auto it = m_segments.find(e); return it != m_segments.end() && it->second.attached; }
uint16_t RvtLandscape::volumeOf(entt::entity e) const { const auto it = m_segments.find(e); return it != m_segments.end() ? it->second.volume : uint16_t(0); }
HE::UUID RvtLandscape::consumerOf(entt::entity e) const { const auto it = m_segments.find(e); return it != m_segments.end() ? it->second.consumer : HE::UUID{}; }

void RvtLandscape::pauseSwap(bool paused)
{
    m_paused = paused;
    for (auto& kv : m_segments)
    {
        Segment& s = kv.second;
        if (!s.swapOn) continue;
        applySwap(kv.first, s, !paused);
    }
}

float RvtLandscape::nativeNearRadius(float metersPerTexel) const
{
    // One mip-0 texel per pixel: a texel of t metres at distance d covers t * H / (2 d tan(fov/2)) pixels.
    const float t = std::max(metersPerTexel > 0.0f ? metersPerTexel : m_settings.metersPerTexel, 1e-3f);
    return t * std::max(m_viewportH, 1.0f) / (2.0f * std::tan(std::clamp(m_fovY, 0.05f, 3.0f) * 0.5f));
}

void RvtLandscape::updateNearChunks(HorizonWorld& live, const glm::vec3& cameraPos, FrameStats& st)
{
    auto& reg = live.registry();
    // HE_RVT_NATIVE_NEAR=0 / 1 overrides the setting (A/B, and the witnesses whose small landscape lies inside the radius).
    static const int envNear = [] { const char* v = std::getenv("HE_RVT_NATIVE_NEAR"); return (v && *v) ? (*v == '0' ? 0 : 1) : -1; }();
    const bool nativeNear = envNear >= 0 ? envNear == 1 : m_settings.nativeNear;
    for (auto& kv : m_segments)
    {
        Segment& seg = kv.second;
        std::unordered_set<uint32_t> next;
        // The radius of the texel this landscape's volume really has (see nativeNearRadius).
        const float r = seg.volumeLive ? nativeNearRadius(m_manager->layout(seg.volume).desc().finestMetersPerTexel)
                                       : nativeNearRadius();
        if (nativeNear && seg.volumeLive && reg.valid(kv.first) && reg.all_of<TerrainComponent>(kv.first))
        {
            const TerrainComponent& tc = reg.get<TerrainComponent>(kv.first);
            const uint32_t n = std::max(tc.builtChunksPerSide, 1u);
            const glm::vec3 pos = HE::worldPositionOf(live, kv.first);
            const float cw = tc.sizeX / float(n), ch = tc.sizeZ / float(n);
            for (auto [e, cc] : reg.view<TerrainChunkComponent>().each())
            {
                if (cc.terrain != kv.first) continue;
                const glm::vec2 mn(pos.x - tc.sizeX * 0.5f + float(cc.cx) * cw, pos.z - tc.sizeZ * 0.5f + float(cc.cz) * ch);
                const float dxz = distToRect(glm::vec2(cameraPos.x, cameraPos.z), mn, mn + glm::vec2(cw, ch));
                const float dy  = std::max(0.0f, cameraPos.y - pos.y - tc.heightScale);   // above the highest the ground can reach
                const float d   = std::sqrt(dxz * dxz + dy * dy);
                const uint32_t id = static_cast<uint32_t>(entt::to_integral(e));
                // Hysteresis: a chunk on the line does not flip every frame.
                if (d < r || (seg.nearChunks.count(id) && d < r * 1.15f)) next.insert(id);
            }
        }
        // A landscape with RVT nodes: its own material is the live part behind a Read, which has no pages on a near chunk.
        const HE::UUID whole = seg.analysis && seg.analysis->split.hasRvtNodes ? seg.fallback : HE::UUID{};
        if (seg.nearWhole != whole)
        {
            seg.nearWhole = whole;
            m_renderer.SetRvtNearMaterial(static_cast<uint32_t>(entt::to_integral(kv.first)), seg.nearWhole);
        }
        if (next != seg.nearChunks)
        {
            seg.nearChunks = std::move(next);
            m_renderer.SetRvtNearChunks(static_cast<uint32_t>(entt::to_integral(kv.first)),
                                        std::vector<uint32_t>(seg.nearChunks.begin(), seg.nearChunks.end()));
        }
        st.nearChunks += static_cast<uint32_t>(seg.nearChunks.size());
    }
}

RvtLandscape::Settings RvtLandscape::settingsFromProject(const HE::ProjectRvtSettings& p)
{
    Settings s;
    s.poolSlots         = static_cast<uint32_t>(p.poolPages);
    s.maxPagesPerFrame  = static_cast<uint32_t>(p.maxPagesPerFrame);
    s.metersPerTexel    = p.metersPerTexel;
    s.nearRadiusM       = p.nearRadiusM;
    s.activationRadiusM = p.activationRadiusM;
    s.nativeNear        = p.nativeNear;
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
    d.segments = static_cast<uint32_t>(m_segments.size());
    for (const auto& kv : m_segments) if (kv.second.swapOn) ++d.activeSegments;
    d.lastPaintMs = m_lastPainting.paintMs;
    d.lastPagesPainted = m_lastPainting.pagesPainted;
    d.pagesPaintedTotal = m_paintedTotal;
    d.materialsRegistered = m_materialsRegistered;
    if (!d.running) return d;
    const rvt::Stats ms = m_manager->stats();
    d.poolSlots = ms.poolSlots; d.resident = ms.resident; d.stale = ms.dirty; d.starved = ms.starved;
    const auto it = m_segments.find(m_debugEntity);
    if (it != m_segments.end() && it->second.volumeLive && m_manager->hasVolume(it->second.volume))
    {
        const uint16_t vol = it->second.volume;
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
    for (auto& kv : m_segments) remove(kv.first, kv.second);
    m_segments.clear();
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
    auto& reg = live.registry();
    const glm::vec2 cam(cameraPos.x, cameraPos.z);

    // The landscapes: terrains (not chunks) with a material, nearest first.
    struct Land { entt::entity e; float dist; };
    std::vector<Land> lands;
    std::set<entt::entity> present;
    size_t terrains = 0;
    for (auto [e, tc] : reg.view<TerrainComponent>().each())
    {
        if (reg.all_of<TerrainChunkComponent>(e)) continue;
        ++terrains;
        if (!reg.all_of<MaterialComponent>(e)) continue;
        const glm::vec3 pos = HE::worldPositionOf(live, e);
        const glm::vec2 mn(pos.x - tc.sizeX * 0.5f, pos.z - tc.sizeZ * 0.5f), mx(pos.x + tc.sizeX * 0.5f, pos.z + tc.sizeZ * 0.5f);
        lands.push_back({ e, distToRect(cam, mn, mx) });
        present.insert(e);
    }
    std::sort(lands.begin(), lands.end(), [](const Land& a, const Land& b) { return a.dist < b.dist; });

    // Landscapes that are gone free their volume.
    for (auto it = m_segments.begin(); it != m_segments.end();)
    {
        if (present.count(it->first)) { ++it; continue; }
        remove(it->first, it->second);
        ++st.detaches;
        it = m_segments.erase(it);
    }
    // The tile landscape's ground (RvtLandscapeTiles.cpp) shares the pool; its position is absolute (the floating origin added).
    bool tiles = false;
    {
        HE_PROFILE_SCOPE_N("Rvt::tileWanted");
        tiles = tileGroundWanted(live);
    }
    const glm::dvec2 camAbs(double(cameraPos.x) + live.origin().x, double(cameraPos.z) + live.origin().z);
    if (lands.empty() && !tiles)
    {
        if (m_poolMade) { m_renderer.DestroyRvtPool(); m_poolMade = false; m_manager.reset(); m_lastStarved = 0; m_starvedWarned = false; }
        note("idle: no landscape with a material in the world (" + std::to_string(terrains) + " landscape(s), 0 with a material)");
        return st;
    }

    // Activation: near ones are attached (one build per frame, nearest first), far ones give their pages back.
    for (const Land& l : lands)
    {
        Segment& seg = m_segments[l.e];
        uint64_t full = 0, geo = 0;
        const uint64_t h = stateHash(live, l.e, seg, full, geo);
        const bool rvtNodes = seg.analysis && seg.analysis->split.hasRvtNodes;
        if (seg.attached && seg.baked)
        {
            // The baked base is a snapshot of the exported ground. An edit the pages read (a sculpt stroke, a paint stroke) ends it for
            // good, whether or not the landscape is near enough to hold a volume right now (a pending edit would otherwise repaint
            // the stale picture when the camera comes back): the segment starts over from the page graphs next to this.
            using J = TerrainComponent::RvtJournal;
            const uint8_t kinds = static_cast<uint8_t>((matRvtEditReaches(seg.reads, kRvtEditSculpt) ? J::kHeight : 0)
                                                     | (matRvtEditReaches(seg.reads, kRvtEditPaint) ? J::kWeights : 0));
            if (reg.get<TerrainComponent>(l.e).rvtJournal.selected(kinds).any)
            {
                HE_LOG_INFO(Scene, "RvtLandscape: segment %u leaves the export's baked base (the ground was edited)",
                            static_cast<unsigned>(entt::to_integral(l.e)));
                seg.bakedOff = true;
                remove(l.e, seg);
                ++st.detaches;
                ++st.bakedDropped;
                st.rescanned = true;
            }
        }
        if (seg.attached && h != seg.stateHash)
        {
            if (rvtNodes && seg.volumeLive && geo == seg.geoHash && seg.baker && seg.baker->rebuildRvtViews())
            {
                // RVT 2.0: a parameter before the Write node moved, the landscape itself did not. The scratch copy, the volume and
                // the pool stay: the three page materials are rebuilt in place from the material's Write inputs, and the resident
                // pages are marked stale, so the budget repaints them from the nearest out. The stale flag is per layer: only the
                // layers whose page hashes moved are marked (a changed roughness repaints the AO/roughness layer, not the colour
                // and normal layers), and a change that is in none of the painted layers (an optional Write pin) marks nothing.
                refreshConsumer(seg);
                if (m_manager)
                {
                    uint8_t mask = 0;
                    for (int k = 0; k < 3; ++k)
                        if (seg.analysis->layer.hash[k] != seg.layerHash[k]) mask |= uint8_t(1u << k);
                    st.pagesStale += markStale(seg, mask, st, /*rect=*/nullptr);
                }
                for (int k = 0; k < 3; ++k) seg.layerHash[k] = seg.analysis->layer.hash[k];
                seg.stateHash = h;
                ++st.pageRebuilds;
            }
            else
            {
                // The view graphs were built from the old values: nothing to patch, start over. (A baked base cannot be patched
                // either: what it was taken of moved, so it is finished.)
                if (seg.baked)
                {
                    HE_LOG_INFO(Scene, "RvtLandscape: segment %u leaves the export's baked base (a page input changed)",
                                static_cast<unsigned>(entt::to_integral(l.e)));
                    seg.bakedOff = true;
                    ++st.bakedDropped;
                }
                remove(l.e, seg);
                ++st.detaches;
                st.rescanned = true;
            }
        }
        else if (seg.attached && full != seg.liveHash)
        {
            // The material changed, but only after the Read node: the live shader follows, no page does.
            ++st.liveOnlyChanges;
            if (seg.baker && seg.baker->rebuildRvtViews(/*views=*/false)) refreshConsumer(seg);
        }
        seg.liveHash = full;
        if (rvtNodes)
        {
            refreshFallback(live, l.e, seg, full);
            if (!seg.swapOn && !seg.fallbackOn && seg.fallback != HE::UUID{}) applySwap(l.e, seg, false);
        }
        const bool near = l.dist <= m_settings.activationRadiusM * (seg.volumeLive ? 1.2f : 1.0f);
        if (!near)
        {
            if (seg.volumeLive) { deactivate(l.e, seg); ++st.detaches; }
            continue;
        }
        if (seg.volumeLive) continue;
        if (seg.failed && seg.failedHash == h) continue;                  // it failed for exactly this: not again every frame
        if (st.attaches >= m_settings.maxAttachesPerFrame) continue;
        if (!attach(live, l.e, seg)) { seg.failed = true; seg.failedHash = h; continue; }
        seg.failed = false;
        seg.stateHash = h;
        seg.geoHash = geo;
        if (seg.analysis) for (int k = 0; k < 3; ++k) seg.layerHash[k] = seg.analysis->layer.hash[k];
        ++st.attaches;
        if (seg.baked) ++st.bakedAttaches;
    }
    st.segments = static_cast<uint32_t>(m_segments.size());
    // A landscape whose material has RVT nodes is drawn by its fallback until its pages are ready, and the renderer applies the
    // swap only while a pool exists: make the pool for the first such landscape even when none is near enough to attach yet.
    if (!m_manager)
        for (const auto& kv : m_segments)
            if (kv.second.analysis && kv.second.analysis->split.hasRvtNodes && ensurePool()) break;
    if (!m_manager && tiles) ensurePool();
    if (m_manager && tiles)
    {
        HE_PROFILE_SCOPE_N("Rvt::tileVolumes");
        tileGroundVolumes(live, camAbs, st);
    }
    if (!m_manager) { note("idle: no landscape near enough (activation radius " + std::to_string(static_cast<int>(m_settings.activationRadiusM)) + " m)"); return st; }

    // The journals: scratch copies up to date, the pages under each change stale.
    std::unordered_map<uint16_t, entt::entity> byVolume;
    for (auto& kv : m_segments)
    {
        Segment& seg = kv.second;
        if (!seg.volumeLive) continue;
        byVolume[seg.volume] = kv.first;
        TerrainComponent& tc = reg.get<TerrainComponent>(kv.first);
        if (!tc.rvtJournal.any) continue;
        // Only the kinds of edit a page reads count (RVT 2.0): a sculpt stroke under pages that read nothing of the height is
        // not a reason to paint anything, nor to bring the scratch copy up to date (nothing in it is read).
        using J = TerrainComponent::RvtJournal;
        const uint8_t kinds = static_cast<uint8_t>((matRvtEditReaches(seg.reads, kRvtEditSculpt) ? J::kHeight : 0)
                                                 | (matRvtEditReaches(seg.reads, kRvtEditPaint) ? J::kWeights : 0));
        const J::Part j = tc.rvtJournal.selected(kinds);
        if (!j.any)
        {
            ++st.journalIgnored;
            tc.rvtJournal.clear();
            continue;
        }
        const glm::vec3 pos = HE::worldPositionOf(live, kv.first);
        if (j.all) seg.baker->syncTerrain(tc, true, glm::vec2(0.0f), glm::vec2(0.0f));
        else       seg.baker->syncTerrain(tc, false, glm::vec2(j.minX, j.minZ), glm::vec2(j.maxX, j.maxZ));
        // Which layers: each layer reads its own part of the ground (the pages it is cut from), so a stroke the colour pages read
        // and the normal pages do not leaves the normal layer alone. Layers with the same kinds share one marking (one rect).
        // A material without RVT nodes is one program for all three layers: all of them read what the pages read.
        const bool perLayer = seg.analysis && seg.analysis->split.hasRvtNodes;
        uint8_t doneKinds[3] = { 0, 0, 0 };
        uint32_t marked = 0;
        for (int k = 0; k < 3; ++k)
        {
            const uint32_t lr = perLayer ? seg.analysis->layer.reads[k] : seg.reads;
            const uint8_t lk = static_cast<uint8_t>((matRvtEditReaches(lr, kRvtEditSculpt) ? J::kHeight : 0)
                                                  | (matRvtEditReaches(lr, kRvtEditPaint) ? J::kWeights : 0));
            const J::Part lj = tc.rvtJournal.selected(lk);
            if (!lj.any) continue;
            uint8_t mask = 0;
            for (int o = 0; o < 3; ++o)
                if (o >= k && doneKinds[o] == 0 && (perLayer ? seg.analysis->layer.reads[o] : seg.reads) == lr) { mask |= uint8_t(1u << o); doneKinds[o] = 1; }
            if (mask == 0) continue;   // an earlier layer with the same reads took it
            if (lj.all)
                marked = std::max(marked, markStale(seg, mask, st, nullptr));
            else
            {
                const glm::vec4 rect(pos.x + lj.minX, pos.z + lj.minZ, pos.x + lj.maxX, pos.z + lj.maxZ);
                marked = std::max(marked, markStale(seg, mask, st, &rect));
            }
        }
        st.pagesStale += marked;
        tc.rvtJournal.clear();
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

    // What the camera needs across all active volumes, ranked together, one budget; exactly that is painted.
    std::vector<rvt::VolumeView> views;
    for (const auto& kv : byVolume)
    {
        rvt::ViewDesc view;
        view.cameraXZ = cam;
        // The radius is set for 0.25 m texels; a finer texel shrinks it in step, so the square stays the same number of pages
        // per mip (at 0.0625 m and 64 m it would be 289 a mip, past any pool, and the volume would never count as filled).
        // The same ground is then served one mip deeper, at the same texel size as before; the feedback asks for more.
        const rvt::VolumeLayout& L = m_manager->layout(kv.first);
        const float texel = L.desc().finestMetersPerTexel;   // after attach's clamp, not the setting
        view.nearRadiusM = m_settings.nearRadiusM * std::min(1.0f, texel / 0.25f);
        // The feedback within distance bands: a pixel may ask for mip m only within band0 * 2^m of the camera (farther it gets
        // the mip of its band, the same page's ancestor). So the finest level stays the metres around the camera where it is
        // visible at all, and a far, steep or mirrored pixel cannot fill the pool with it.
        // The band of mip m reaches where its texel shrinks to a pixel (nativeNearRadius() * 2^m): a pixel never gets a page
        // finer than it can show, and every pixel up to there gets the one it can. The camera square above stays small.
        const float band0 = std::max(view.nearRadiusM, nativeNearRadius(texel));
        for (const auto& f : m_feedback)   // rvtFeedbackKey: volume 5 | mip 5 | x 11 | y 11
        {
            if ((f.first >> 27) != kv.first) continue;
            int mip = int((f.first >> 22) & 31u), x = int((f.first >> 11) & 2047u), y = int(f.first & 2047u);
            if (mip >= L.mipCount() || x >= L.pagesPerSide(mip) || y >= L.pagesPerSide(mip)) continue;
            glm::vec2 mn, mx;
            L.pageRect(mip, x, y, mn, mx, false);
            const glm::vec2 c = (mn + mx) * 0.5f;
            const float d = std::max(std::abs(c.x - cam.x), std::abs(c.y - cam.y));
            while (mip + 1 < L.mipCount() && d > band0 * float(1 << mip)) { ++mip; x >>= 1; y >>= 1; }
            view.requested.push_back({ kv.first, uint8_t(mip), uint16_t(x), uint16_t(y) });
            view.requestedAge.push_back(feedbackAge(f.second));
        }
        views.push_back({ kv.first, std::move(view) });
    }
    if (tiles) tileGroundViews(camAbs, views);
    m_manager->beginFrame();
    // A time budget for the painting, once the first fill is done (until then the ground is drawn without the pages, and the fill
    // should be over quickly): as many pages as fit in kPaintBudgetMs at the cost a page has had lately, at least one, at most the
    // setting. A tile-ground page renders its three layers as three frames (~4 ms on the 100 km Catania), so eight a frame were
    // 30 ms in flight; the pages a fast camera wants then arrive a few frames later, over the coarser page that stands in for them.
    {
        static const double kPaintBudgetMs = [] { const char* v = std::getenv("HE_RVT_PAINT_BUDGET_MS"); return (v && *v) ? std::atof(v) : 6.0; }();
        bool allFilled = !(tiles && ((m_tiles.volumeLive && !m_tiles.filled) || (m_tiles.far_.volumeLive && !m_tiles.far_.filled)));
        for (const auto& kv : m_segments)
            if (kv.second.volumeLive && !kv.second.filled) allFilled = false;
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
        {
            if (tileGroundOwns(kv.first)) { st.pagesPainted += paintTileGround(live, kv.first, kv.second); continue; }
            Segment& seg = m_segments[byVolume[kv.first]];
            seg.baker->paintBegin();
            st.pagesPainted += rvt::paintPages(*seg.baker, kv.second, m_pagePx);
            seg.baker->paintEnd();
        }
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
    // The pages went quiet: let go of the scratch landscape's chunk meshes on the GPU (HE_RVT_IDLE_RELEASE = seconds, 0 = never).
    // The next page draw uploads them again, which is one hitch of the size of the geometry, so not at the first quiet frame.
    {
        static const double idleS = [] { const char* v = std::getenv("HE_RVT_IDLE_RELEASE"); return (v && *v) ? std::atof(v) : 5.0; }();
        const auto now = std::chrono::steady_clock::now();
        if (st.pagesPainted)
        {
            m_lastPaintAt = now;
            for (auto& kv : m_segments) kv.second.meshesReleased = false;
        }
        else if (idleS > 0.0 && std::chrono::duration<double>(now - m_lastPaintAt).count() >= idleS)
            for (auto& kv : m_segments)
            {
                Segment& seg = kv.second;
                if (!seg.baker || !seg.volumeLive || seg.meshesReleased) continue;
                const uint32_t n = seg.baker->releaseIdleMeshes();
                seg.meshesReleased = true;
                HE_LOG_INFO(Scene, "RvtLandscape: %u scratch chunk mesh(es) released from the GPU after %.0f s without a page", n, idleS);
            }
    }
    m_debugEntity = entt::null;
    for (const Land& l : lands)                      // nearest first
        if (const auto f = m_segments.find(l.e); f != m_segments.end() && f->second.volumeLive) { m_debugEntity = l.e; break; }

    // The page tables (one per volume, when a page came or went), the first-fill latch and the swap.
    for (auto& kv : m_segments)
    {
        Segment& seg = kv.second;
        if (!seg.volumeLive) continue;
        // The debug view's stale marks change with the dirty flags, which a normal table does not show: fold their version in
        // (and the switch itself) so toggling the view or invalidating a page uploads the table again, and only then.
        const uint64_t tv = m_manager->tableVersion(seg.volume)
                          + (m_debugView ? ((m_manager->dirtyVersion() + 1) << 40) : 0ull);
        if (tv != seg.uploadedVersion)
        {
            std::vector<std::vector<uint32_t>> mips;
            for (int m = 0; m < m_manager->layout(seg.volume).mipCount(); ++m) mips.push_back(m_manager->pageTable(seg.volume, m, m_debugView));
            if (m_renderer.SetRvtPageTable(seg.consumer, mips)) { seg.uploadedVersion = tv; ++st.tablesUploaded; }
        }
        // Drawn from the pages once the first fill is complete (before that the coarse fallback would show a blurry landscape
        // for a few frames), and it stays on afterwards: a stale or missing page degrades, it does not switch back.
        if (!seg.filled && seg.uploadedVersion == tv && m_manager->missing(seg.volume) == 0) seg.filled = true;
        const bool want = seg.filled && !m_paused;
        if (want != seg.swapOn)
        {
            applySwap(kv.first, seg, want);
            seg.swapOn = want;
        }
        if (seg.swapOn) ++st.activeSegments;
    }
    updateNearChunks(live, cameraPos, st);
    if (tiles)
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
    if (st.pagesPainted || st.pagesStale || st.tablesUploaded || st.rescanned || st.attaches || st.detaches)
    {
        uint32_t bakedSegs = 0;
        for (const auto& kv : m_segments) if (kv.second.baked && kv.second.volumeLive) ++bakedSegs;
        HE_LOG_INFO(Scene, "RvtLandscape: %u page(s) painted, %u marked stale, %u table(s) uploaded, %u attached (%u from the baked base), %u released, %u/%u segment(s) drawn from pages (%u from the baked base), %u resident, %u stale, painting took %.1f ms; %u page(s) wanted by feedback, %u chunk(s) native near (radius %.0f m)",
                    st.pagesPainted, st.pagesStale, st.tablesUploaded, st.attaches, st.bakedAttaches, st.detaches, st.activeSegments, st.segments, bakedSegs, ms.resident, ms.dirty, st.paintMs,
                    st.feedbackPages, st.nearChunks, double(nativeNearRadius()));
    }
    return st;
}

} // namespace HE::landscape
