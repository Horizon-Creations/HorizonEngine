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

} // namespace ClusterBuild
