#pragma once
#include <filesystem>
#include <string>
#include "ContentManager/Assets.h"
#include "ContentManager/ClusterMesh.h"

// Offline cluster LOD build (gpu-driven step 11): turns a static mesh into the cluster
// DAG of HE::ClusterMesh with meshoptimizer's clusterlod (clusters of <= 128 triangles,
// groups simplified with locked borders, error and sphere monotonic up to the roots).
// Each material section is built on its own; vertices on a border between sections are
// locked, so sections never open a crack against each other. Deterministic: the same
// mesh builds the same bytes.
namespace ClusterBuild
{

// Empty `groups` when the mesh has no triangles.
HE::ClusterMesh build(const StaticMeshAsset& mesh);
// A skinned mesh's DAG (gpu-driven step 14): the same build over its geometry; the bones stay with the source vertices.
HE::ClusterMesh build(const SkeletalMeshAsset& mesh);

// Builds the (static or skeletal) mesh file `contentRoot/meshPath` and writes the DAG into it as CHUNK_CLOD
// (replacing an older one; every other chunk is kept). `error` says why on false.
bool writeToFile(const std::filesystem::path& contentRoot, const std::string& meshPath, std::string* error = nullptr);

// ── Meshes imported before the DAG, or before this builder (gpu-driven step 51) ─────────────────────────────────────────
// Would the renderer draw this mesh better with a DAG of its own making: raw geometry of more than one cluster, none (or an older
// builder's) in the file, and not switched off there. Says nothing about its materials.
bool wantsDerived(const StaticMeshAsset& mesh);
// Such a mesh's DAG (CHUNK_CLOD bytes) out of the project's derived data, `cacheDir`/<uuid>.clod, or built and kept there: the
// mesh file is not touched. Empty when the mesh does not want one, draws a material that is not opaque (what an import asks
// too), or has none to build. The cached one counts for this very geometry and builder only. Any thread, one at a time per
// mesh; loads the mesh and its materials with a ContentManager of its own.
std::vector<uint8_t> derivedDag(const std::filesystem::path& contentRoot, const std::string& meshPath, const std::filesystem::path& cacheDir);
// Only the kept one, for a mesh being loaded; empty when there is none for this geometry and builder.
std::vector<uint8_t> keptDag(const StaticMeshAsset& mesh, const std::filesystem::path& cacheDir);
// <project>/Saved/ClusterDags for a content root <project>/Content.
std::filesystem::path derivedDagDir(const std::filesystem::path& contentRoot);

} // namespace ClusterBuild
