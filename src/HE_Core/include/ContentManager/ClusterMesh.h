#pragma once
#include <atomic>
#include <cstdint>
#include <vector>
#include "Types/Defines.h"
#include "Types/UUID.h"
#include <utility>

// A static mesh as a cluster LOD DAG (gpu-driven step 11, Nanite-style). Built offline by
// HorizonImporters' ClusterBuild (meshoptimizer's clusterlod) and kept in the mesh's own
// file as the optional tail chunk HAsset::CHUNK_CLOD; this is its decoded form and the
// single source of its byte layout. Nothing here needs meshoptimizer.
//
// The DAG: every cluster (<= 128 triangles) belongs to one group; a group of the next
// coarser level was simplified from the clusters of the group its clusters name in
// `refined`. A cut for an error threshold t draws cluster c when
//     groups[c.group].error > t   and   (c.refined < 0 or groups[c.refined].error <= t)
// Both errors and spheres are monotonic along `refined` (the coarser group's are never
// smaller), which is what makes a per-cluster test pick a crack-free cut.
//
// Geometry lives in pages of at most kClusterPageBytes; a group never straddles a page,
// so a page is the unit step 16 streams. Per cluster, at its page offset:
//   vertexCount records of a bit stream (LSB first), each
//     position x, y, z   bits[0..2] each, grid units from the cluster's origin
//     u, v               bits[3..4] each, UV grid units from the cluster's uvOrigin
//     normal             2 x kClusterNormalBits, octahedral
//   padding to 4 B, then triangleCount x 3 local vertex indices of 7 bits each (a cluster has
//   at most 128 vertices), LSB first, padding to 4 B.
// Positions and UVs sit on ONE grid per mesh (posOrigin + q * posStep, uv = q * uvStep),
// and each cluster stores only as many bits as its own extent on that grid needs. A
// vertex two clusters share decodes to the same floats in both, so a cut has no cracks.
namespace HE
{

inline constexpr uint32_t kClusterPageBytes   = 128u * 1024u;
inline constexpr uint32_t kClusterNormalBits  = 10u;
inline constexpr uint32_t kClusterMeshVersion = 4u;   // what ClusterBuild writes; ClusterMesh.cpp says what each version means

struct ClusterMesh
{
	struct Group
	{
		float    center[3] = {};   // simplified bounds, object space
		float    radius    = 0.0f;
		float    error     = 0.0f; // object-space metres; FLT_MAX for a group that is never replaced
		int32_t  depth     = 0;    // DAG level (0 = source triangles)
		uint32_t page      = 0;
	};
	struct Cluster
	{
		uint32_t group   = 0;
		int32_t  refined = -1;     // group it was simplified from; -1 = source triangles
		float    center[3] = {};   // culling sphere, object space
		float    radius  = 0.0f;
		int32_t  origin[3]   = {}; // grid units
		int32_t  uvOrigin[2] = {}; // UV grid units
		uint8_t  bits[5]     = {}; // x, y, z, u, v bit widths (0..24)
		uint32_t section = 0;      // the mesh's material slot
		uint32_t page    = 0;
		uint32_t offset  = 0;      // bytes into the page
		uint32_t vertexCount   = 0;
		uint32_t triangleCount = 0;
	};

	uint32_t version = kClusterMeshVersion;   // the chunk's; kept when a pack splits an older one
	uint32_t sourceTriangles = 0;  // the LOD0 mesh it was built from; a mismatch = stale
	uint32_t sourceVertices  = 0;
	float    posOrigin[3] = {};
	float    posStep      = 1.0f;
	float    uvStep       = 1.0f;
	std::vector<Group>                groups;
	std::vector<Cluster>              clusters;
	std::vector<std::vector<uint8_t>> pages;

	static uint32_t vertexBits(const Cluster& c)
	{
		return c.bits[0] + c.bits[1] + c.bits[2] + c.bits[3] + c.bits[4] + 2u * kClusterNormalBits;
	}
	// Bytes of the vertex stream (padded to 4); the triangles follow it.
	static uint32_t vertexBytes(const Cluster& c) { return ((c.vertexCount * vertexBits(c) + 31u) / 32u) * 4u; }
	static uint32_t triangleBytes(const Cluster& c) { return ((c.triangleCount * 21u + 31u) / 32u) * 4u; }

	// Cluster c's vertex v (object space) and triangle t (local indices).
	HE_API void vertex(const Cluster& c, uint32_t v, float pos[3], float normal[3], float uv[2]) const;
	HE_API void triangle(const Cluster& c, uint32_t t, uint32_t out[3]) const;
	// Cluster c's vertex v as the encoder stored it: grid position, UV grid, octahedral normal.
	HE_API void vertexKey(const Cluster& c, uint32_t v, int64_t pos[3], int64_t uv[2], uint32_t normal[2]) const;

	bool selected(const Cluster& c, float threshold) const
	{
		return groups[c.group].error > threshold && (c.refined < 0 || groups[c.refined].error <= threshold);
	}

	// gpu-driven step 16: the cut over a DAG of which only some pages are resident (`resident`, one byte per page). A
	// group on a page that is not there reads as an error below every threshold: its own clusters never draw, and the
	// clusters simplified from it draw in its place (coarser, no hole). That is selected() on errors changed by a
	// monotonic map, so the cut stays crack-free as long as the resident set is closed toward the coarse side
	// (closeResidency): a resident group's coarser groups are resident too.
	bool selectedResident(const Cluster& c, float threshold, const std::vector<uint8_t>& resident) const
	{
		constexpr float kMissing = -3.0e38f;
		const Group& g = groups[c.group];
		if (!resident[g.page] || !(g.error > threshold)) return false;
		return c.refined < 0 || (resident[groups[c.refined].page] ? groups[c.refined].error : kMissing) <= threshold;
	}
	// Per page, the pages that must be resident with it: those of the coarser groups its groups were simplified into.
	HE_API std::vector<std::vector<uint32_t>> coarserPages() const;
	// Adds to `resident` what the pages in it need (coarserPages, transitively).
	HE_API void closeResidency(std::vector<uint8_t>& resident) const;
};

// CHUNK_CLOD (de)serialization. decode is bounds-checked (false for a truncated or
// inconsistent chunk: a cluster past its page, a group or refined index out of range).
HE_API std::vector<uint8_t> encodeClusterMesh(const ClusterMesh& cm);
HE_API bool decodeClusterMesh(const std::vector<uint8_t>& bytes, ClusterMesh& out);
// The source triangle/vertex counts from the chunk's head, without decoding the rest.
HE_API bool clusterMeshSource(const std::vector<uint8_t>& bytes, uint32_t& triangles, uint32_t& vertices);
// The chunk's version (0 for an empty one): below kClusterMeshVersion a rebuild draws better.
HE_API uint32_t clusterMeshVersion(const std::vector<uint8_t>& bytes);

// gpu-driven step 16d: a packed mesh's DAG with its pages apart (HAsset::CHUNK_CLDH). The head is CHUNK_CLOD's layout
// with every page but the roots' closure written empty; each other page is a pak entry of its own, raw page bytes, under
// clusterPageId(mesh, page). The table says, per page, the entry, its size and the hash64 of its bytes (zero size: the
// page is in the head). The pak's own content hash covers the stored bytes; the table's hash catches a page entry of
// another build beside this head (an incremental pack).
struct ClusterPageRef
{
	HE::UUID id;
	uint32_t size = 0;
	uint64_t hash = 0;
};
HE_API HE::UUID clusterPageId(const HE::UUID& mesh, uint32_t page);
HE_API uint64_t clusterPageHash(const std::vector<uint8_t>& bytes);
// CHUNK_CLOD bytes -> CHUNK_CLDH bytes and the page entries. False (nothing out) for a DAG that cannot be read or whose
// pages are all in the roots' closure (nothing to stream: the mesh keeps CHUNK_CLOD).
HE_API bool splitClusterPages(const std::vector<uint8_t>& clod, const HE::UUID& mesh, std::vector<uint8_t>& cldh,
                              std::vector<std::pair<HE::UUID, std::vector<uint8_t>>>& pages);
HE_API std::vector<uint8_t> encodeClusterHead(const std::vector<uint8_t>& head, const std::vector<ClusterPageRef>& refs);
// CHUNK_CLDH bytes -> the head (CHUNK_CLOD layout, decodeClusterMesh with partial) and the table.
HE_API bool decodeClusterHead(const std::vector<uint8_t>& cldh, std::vector<uint8_t>& head, std::vector<ClusterPageRef>& refs);
// decode with `partial`: a cluster on an empty page is not checked against it (its page comes later; clusterPageValid
// checks it then).
HE_API bool decodeClusterMesh(const std::vector<uint8_t>& bytes, ClusterMesh& out, bool partial);
// Whether `bytes`, read for page `page`, hold every cluster on it, in bounds. Reads cm's clusters only, never cm.pages:
// a worker checks a page while the main thread fills others.
HE_API bool clusterPageValid(const ClusterMesh& cm, uint32_t page, const std::vector<uint8_t>& bytes);

// A skinned mesh's DAG (gpu-driven step 14) keeps no bone data: per DAG vertex (clusters in order, each cluster's vertices
// in order) the source vertex it was encoded from, found again by its grid position, UV and normal, so its bones are the
// source's. Several source vertices on one key (welded twins differing only in bone data) give the lowest index, so every
// copy of a vertex poses identically. ~0u where nothing matches (a DAG of other geometry).
HE_API std::vector<uint32_t> clusterVertexSources(const ClusterMesh& cm, const float* positions, const float* normals,
                                                  const float* uvs, size_t vertexCount);

// Set by a renderer whose cluster LOD path runs (gpu-driven step 12): a mesh with a DAG then draws its cut at every
// distance, so LODSystem::bindAssetLevels gives it no discrete levels (they would swap the mesh for one without a DAG).
HE_API std::atomic<bool>& clusterLodActive();

// Octahedral normal to/from two unsigned kClusterNormalBits values.
HE_API void octEncode(const float n[3], uint32_t out[2]);
HE_API void octDecode(const uint32_t in[2], float n[3]);

} // namespace HE
