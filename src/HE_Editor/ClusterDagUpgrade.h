#pragma once
#include "Types/UUID.h"
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

class ContentManager;
struct StaticMeshAsset;

// Meshes imported before the cluster LOD, or before its current builder, get their DAG without anybody asking (gpu-driven step
// 51): a mesh that is loaded without one is built in the background (one at a time, low priority) into the project's derived
// data, <project>/Saved/ClusterDags, and the loaded asset takes it. The mesh file is never written: Saved/ can be deleted at any
// time, and the export asks for the same DAGs (ExportSettings::clusterDag). HE_CLUSTER_DERIVE=0 leaves such meshes alone.
namespace HE::Ed
{
class ClusterDagUpgrade
{
public:
	ClusterDagUpgrade();
	~ClusterDagUpgrade();
	static bool enabled();
	// ContentManager::setOnStaticMeshLoaded's listener: the mesh takes the DAG kept for it, else it is queued for one.
	void onLoaded(StaticMeshAsset& mesh, const std::filesystem::path& contentRoot);
	// Once per frame on the main thread: starts the next build, hands over what is done. Returns the meshes whose DAG changed
	// (the caller invalidates them in the renderer).
	std::vector<HE::UUID> tick(ContentManager& cm);
	size_t waiting() const;   // meshes still to be built (tests, the log)

private:
	struct State;
	std::shared_ptr<State> m;   // the job keeps it alive past the editor's shutdown
};
} // namespace HE::Ed
