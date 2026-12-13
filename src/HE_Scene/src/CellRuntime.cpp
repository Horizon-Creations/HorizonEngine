#include "HorizonScene/CellRuntime.h"
#include <algorithm>
#include "HorizonScene/CellPhysics.h"
#include "HorizonScene/EngineApi.h"
#include "HorizonScene/HorizonWorld.h"
#include "HorizonScene/TransformHierarchy.h"
#include "HorizonScene/SceneSystems.h"
#include "HorizonScene/Components/HierarchyComponent.h"
#include <unordered_set>
#include "HorizonScene/Net/NetGameSession.h"
#include "HorizonScene/Components/CameraComponent.h"
#include "HorizonScene/Components/TransformComponent.h"
#include <Diagnostics/Log.h>
#include <glm/geometric.hpp>

namespace HE
{

CellRuntime::CellRuntime(ICellHost& host) : m_host(host) {}

namespace
{
// The context the cells' state goes through: the world streamed into, the host's
// physics world, and whatever the host adds (its script runtime).
impl::Ctx stateCtx(ICellHost& host, HorizonWorld& world)
{
	impl::Ctx c;
	c.world   = &world;
	c.physics = host.cellPhysics();
	host.cellApiCtx(c);
	c.world = &world;   // the one the cells are in, whatever the host thinks
	return c;
}
} // namespace

CellRuntime::~CellRuntime()
{
	dropTokens();
}

void CellRuntime::dropTokens()
{
	for (auto& [root, token] : m_tokens) token.cancel();
	m_tokens.clear();
	m_cellRefs.clear();
}

bool CellRuntime::cellDrawReady(int x, int z)
{
	const entt::entity root = m_streamer.rootOf(x, z);
	if (root == entt::null) return false;
	const auto it = m_cellRefs.find(static_cast<uint32_t>(root));
	if (it == m_cellRefs.end()) return true;
	std::vector<HE::UUID>& refs = it->second;
	refs.erase(std::remove_if(refs.begin(), refs.end(), [this](const HE::UUID& id) { return !m_host.cellAssetPending(id); }),
	           refs.end());
	if (!refs.empty()) return false;
	m_cellRefs.erase(it);
	return true;
}

void CellRuntime::begin(HorizonWorld& world, const std::string& manifestJson)
{
	dropTokens();
	m_streamer.reset();
	m_state.reset();
	m_world         = &world;
	m_manifestJson  = manifestJson;
	m_hasLastCamera = false;
	if (manifestJson.empty()) return;
	CellManifest manifest;
	if (!CellManifest::parse(manifestJson, manifest) || manifest.empty())
	{
		HE_LOG_WARN(World, "%s", "CellRuntime: the scene's cell manifest is malformed; "
		                         "only the base scene is loaded");
		return;
	}

	auto reader = [this](const std::string& path) { return m_host.openCellFile(path); };
	CellStreamer::Hooks hooks;
	// What the session has seen go is not built again (CellState's tombstones).
	hooks.skip = [this](const HE::UUID& id) { return m_state.isTombstoned(id); };
	// A cell is built in slices, and each brings its own entities: their bodies and
	// their asset loads start with the slice, inside the frame's budget, instead of
	// all at once when the last one is done. One token per cell, made with its first
	// slice, so that unloading the cell cancels the loads of every slice.
	hooks.loadedSlice = [this](entt::entity root, const std::vector<entt::entity>& created)
	{
		// First what the session remembers of what changed in the cell: a thing that
		// moved stands where it was before its body is made, so the body is made there.
		impl::Ctx ctx = stateCtx(m_host, *m_world);
		m_state.sliceBuilt(ctx, root, created, m_streamer.keepsIds(root));
		// The slice's bodies go in as one charge (cellSliceBodies is the call the
		// tests make too).
		if (PhysicsWorld* physics = m_host.cellPhysics())
			cellSliceBodies(*physics, *m_world, created);
		std::vector<uint32_t> ids;
		ids.reserve(created.size());
		for (entt::entity e : created) ids.push_back(static_cast<uint32_t>(e));
		auto token = m_tokens.find(static_cast<uint32_t>(root));
		if (token == m_tokens.end())
			token = m_tokens.emplace(static_cast<uint32_t>(root), CancelToken::create()).first;
		m_host.streamCellAssets(*m_world, token->second, ids);
		std::vector<HE::UUID>& refs = m_cellRefs[static_cast<uint32_t>(root)];
		for (const HE::UUID& id : SceneSystems::collectAssetRefs(*m_world, ids)) refs.push_back(id);
	};
	hooks.loaded = [this](entt::entity root, const std::vector<entt::entity>& all)
	{
		// Only what is still there: a script of the base may have destroyed some of
		// it between two slices.
		const entt::registry& reg = m_world->registry();
		std::vector<entt::entity> created;
		created.reserve(all.size());
		for (entt::entity e : all)
			if (reg.valid(e)) created.push_back(e);
		m_host.cellLoaded(*m_world, root, created);
		// The Save Game variables last: they need the class instances, which are the
		// host's to start.
		impl::Ctx ctx = stateCtx(m_host, *m_world);
		m_state.cellBuilt(ctx, root);
	};
	hooks.unloading = [this](entt::entity root)
	{
		// What the session keeps of the cell first, while its scripts still run (their
		// Save Game variables) — unless the session ends with it. Then the host, while
		// the cell is whole. Then the bodies, in a pass of their own, with the joints
		// that name them kept for the cell's return (a door of the base hinged to a
		// frame in the cell). Then the loads nobody wants any more.
		if (m_clearing)
			m_state.forgetCell(root);
		else
		{
			impl::Ctx ctx = stateCtx(m_host, *m_world);
			m_state.cellUnloading(ctx, root);
		}
		m_host.cellUnloading(*m_world, root);
		if (!m_clearing)
		{
			// What the cell names, for releaseCellAssets once nothing else does.
			std::vector<uint32_t> tree;
			std::vector<entt::entity> pending{ root };
			const entt::registry& reg = m_world->registry();
			while (!pending.empty())
			{
				const entt::entity e = pending.back();
				pending.pop_back();
				if (!reg.valid(e)) continue;
				tree.push_back(static_cast<uint32_t>(e));
				if (const auto* h = reg.try_get<HierarchyComponent>(e))
					pending.insert(pending.end(), h->children.begin(), h->children.end());
			}
			for (const HE::UUID& id : SceneSystems::collectAssetRefs(*m_world, tree)) m_releaseCandidates.push_back(id);
		}
		if (PhysicsWorld* physics = m_host.cellPhysics())
			cellUnloadBodies(*physics, *m_world, root);
		if (const auto t = m_tokens.find(static_cast<uint32_t>(root)); t != m_tokens.end())
		{
			t->second.cancel();
			m_tokens.erase(t);
		}
		m_cellRefs.erase(static_cast<uint32_t>(root));
	};
	// A cell is not started when the physics world has no room for its bodies.
	hooks.bodiesFit = [this](uint32_t bodies)
	{
		const PhysicsWorld* physics = m_host.cellPhysics();
		return !physics || cellBodiesFit(*physics, bodies);
	};
	m_streamer.begin(manifest, std::move(reader), std::move(hooks));
}

void CellRuntime::update(HorizonWorld& world, float dt, double budgetMs)
{
	const std::string& manifestJson = world.cellManifestJson();
	if (m_world != &world || manifestJson != m_manifestJson)
		begin(world, manifestJson);
	if (!m_streamer.active()) return;

	// The lookahead follows an anchor's motion; a jump (a teleport, a respawn) is
	// not a speed, so anything faster than an airliner counts as standing.
	const auto velocityOf = [dt](const glm::dvec3& now, const glm::dvec3* last)
	{
		if (!last || dt <= 0.0f) return glm::vec3(0.0f);
		const glm::vec3 v((now - *last) / static_cast<double>(dt));
		return glm::length(v) > 300.0f ? glm::vec3(0.0f) : v;
	};

	std::vector<CellPlayer> players;
	m_host.cellPlayers(world, players);

	std::vector<CellAnchor> anchors;
	anchors.reserve(1 + players.size() + m_pins.size());
	glm::dvec3 camera(0.0);
	if (cameraAnchor(world, camera))
	{
		CellAnchor cam;
		cam.position = camera;
		cam.velocity = velocityOf(camera, m_hasLastCamera ? &m_lastCamera : nullptr);
		m_lastCamera    = camera;
		m_hasLastCamera = true;
		anchors.push_back(cam);
	}
	// Every player, each with their own lookahead. On a server these are the only
	// anchors there are; on a host the one the camera follows is counted twice,
	// which costs a scan and changes nothing.
	std::unordered_map<uint32_t, glm::dvec3> lastPlayers;
	lastPlayers.reserve(players.size());
	for (const CellPlayer& p : players)
	{
		const auto last = m_lastPlayers.find(p.id);
		CellAnchor a;
		a.position = p.position;
		a.velocity = velocityOf(p.position, last != m_lastPlayers.end() ? &last->second : nullptr);
		anchors.push_back(a);
		lastPlayers[p.id] = p.position;
	}
	m_lastPlayers = std::move(lastPlayers);
	// A pin stands still; its radius in units of the manifest's load radius.
	const float loadRadius = m_streamer.manifest().loadRadius;
	for (const auto& [handle, p] : m_pins)
	{
		CellAnchor a;
		a.position    = p.position;
		a.radiusScale = p.radius > 0.0f && loadRadius > 0.0f ? p.radius / loadRadius : 1.0f;
		anchors.push_back(a);
	}
	if (anchors.empty()) return;
	m_streamer.update(world, anchors, budgetMs);

	// The unloaded cells' assets that nothing in the world names any more, once nothing is on its way in.
	const CellStreamer::Stats& st = m_streamer.stats();
	if (!m_releaseCandidates.empty() && st.inFlight == 0 && st.ready == 0 && st.building == 0)
	{
		const std::vector<HE::UUID> refs = SceneSystems::collectAssetRefs(world);
		std::unordered_set<HE::UUID> seen(refs.begin(), refs.end());   // what stays, then what was already named
		std::vector<HE::UUID> unused;
		for (const HE::UUID& id : m_releaseCandidates)
			if (seen.insert(id).second) unused.push_back(id);
		m_releaseCandidates.clear();
		if (!unused.empty()) m_host.releaseCellAssets(unused);
	}
}

int CellRuntime::pin(const glm::dvec3& absolute, float radius)
{
	const int handle = m_nextPin++;
	m_pins[handle] = { absolute, radius };
	return handle;
}

bool CellRuntime::unpin(int handle)
{
	return m_pins.erase(handle) != 0;
}

void CellRuntime::clear(HorizonWorld& world)
{
	// The streamer only has cells in the world it streamed into; another world's
	// entities are not its to destroy.
	if (m_world == &world)
	{
		m_clearing = true;
		m_streamer.clear(world);
		m_clearing = false;
	}
	reset();
}

void CellRuntime::reset()
{
	dropTokens();
	m_streamer.reset();
	m_state.reset();
	m_world = nullptr;
	m_manifestJson.clear();
	m_hasLastCamera = false;
	m_lastPlayers.clear();
	m_pins.clear();
	m_releaseCandidates.clear();
}

bool CellRuntime::cameraAnchor(HorizonWorld& world, glm::dvec3& absolute)
{
	for (auto e : world.registry().view<TransformComponent, CameraComponent>())
	{
		absolute = glm::dvec3(worldPositionOf(world, e)) + world.origin();
		return true;
	}
	return false;
}

void sessionPlayers(NetGameSession* session, HorizonWorld& world, std::vector<CellPlayer>& out)
{
	if (!session || !session->isActive() || !session->isAuthority()) return;
	// Net ids are the session's world's; another world's entity under the same
	// number is somebody else.
	if (session->world() != &world) return;
	GameReplication* replication = session->replication();
	if (!replication) return;
	auto& reg = world.registry();
	for (const Net::Game::PlayerInfo& p : session->roster().players())
	{
		if (p.characterNetId == 0) continue;
		const entt::entity e = replication->entityOf(p.characterNetId);
		if (e == entt::null || !reg.valid(e) || !reg.all_of<TransformComponent>(e)) continue;
		out.push_back({ p.id, glm::dvec3(worldPositionOf(world, e)) + world.origin() });
	}
}

} // namespace HE
