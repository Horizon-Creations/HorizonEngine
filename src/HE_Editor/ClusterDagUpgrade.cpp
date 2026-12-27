#include "ClusterDagUpgrade.h"
#include "ClusterBuild.h"
#include "ContentManager/ContentManager.h"
#include "Diagnostics/Logger.h"
#include "JobSystem/JobSystem.h"

#include <cstdlib>
#include <deque>
#include <exception>
#include <mutex>
#include <string_view>

namespace HE::Ed
{
struct ClusterDagUpgrade::State
{
	struct Item { HE::UUID id; std::string path; size_t indices = 0, vertices = 0; std::vector<uint8_t> dag; };
	std::deque<Item>  queue;      // main thread
	std::mutex        lock;       // done, running
	std::vector<Item> done;
	bool              running = false;
	size_t            built = 0;
};

ClusterDagUpgrade::ClusterDagUpgrade() : m(std::make_shared<State>()) {}
ClusterDagUpgrade::~ClusterDagUpgrade() = default;

bool ClusterDagUpgrade::enabled()
{
	static const bool on = [] { const char* e = std::getenv("HE_CLUSTER_DERIVE"); return !(e && *e == '0'); }();
	return on;
}

void ClusterDagUpgrade::onLoaded(const StaticMeshAsset& mesh)
{
	// The engine's own content is not the project's to derive from: it ships with its DAGs.
	if (!enabled() || mesh.path.empty() || std::string_view(mesh.path).starts_with("Engine/") || !ClusterBuild::wantsDerived(mesh)) return;
	for (const State::Item& i : m->queue) if (i.id == mesh.id) return;
	m->queue.push_back({ mesh.id, mesh.path, mesh.indices.size(), mesh.vertices.size(), {} });
}

std::vector<HE::UUID> ClusterDagUpgrade::tick(ContentManager& cm)
{
	std::vector<State::Item> done;
	bool running;
	{
		std::lock_guard<std::mutex> l(m->lock);
		done.swap(m->done);
		running = m->running;
	}
	std::vector<HE::UUID> changed;
	for (State::Item& i : done)
	{
		// Reimported or switched off while the build ran: its next load asks again.
		const StaticMeshAsset* now = cm.getStaticMesh(i.id);
		if (i.dag.empty() || !now || now->indices.size() != i.indices || now->vertices.size() != i.vertices || !ClusterBuild::wantsDerived(*now)) continue;
		StaticMeshAsset* mesh = cm.getStaticMeshMutable(i.id);
		mesh->clustersDerived = mesh->clusters.empty();   // an older DAG of the file's own is replaced by the next save, a new one is not added
		mesh->clusters = std::move(i.dag);
		changed.push_back(i.id);
		++m->built;
	}
	if (!running && !m->queue.empty())
	{
		State::Item next = std::move(m->queue.front());
		m->queue.pop_front();
		{ std::lock_guard<std::mutex> l(m->lock); m->running = true; }
		globalPool().post([state = m, root = std::filesystem::path(cm.contentRoot()), next = std::move(next)]() mutable
		{
			try { next.dag = ClusterBuild::derivedDag(root, next.path, ClusterBuild::derivedDagDir(root)); }
			catch (const std::exception& e) { HE_LOG_WARN(Editor, "Cluster LOD of '%s' could not be made: %s", next.path.c_str(), e.what()); }
			std::lock_guard<std::mutex> l(state->lock);
			state->done.push_back(std::move(next));
			state->running = false;
		}, "ClusterDagDerive", 1, HE::JobPriority::Low);
	}
	else if (!running && done.size() && m->built)
	{
		HE_LOG_INFO(Editor, "Cluster LOD: %zu meshes imported before it have their data now (Saved/ClusterDags)", m->built);
		m->built = 0;
	}
	return changed;
}

size_t ClusterDagUpgrade::waiting() const
{
	std::lock_guard<std::mutex> l(m->lock);
	return m->queue.size() + m->done.size() + (m->running ? 1 : 0);
}
} // namespace HE::Ed
