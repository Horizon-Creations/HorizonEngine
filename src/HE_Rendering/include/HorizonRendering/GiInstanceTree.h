// The tree over the INSTANCES of the software ray tracing scene (the shadow, probe and reflection kernels without
// ray tracing hardware). They used to try every instance per ray: 37 ms of mirror in a village of 5000 objects.
//
// It needs no buffer of its own. The nodes go behind the instances in the same buffer, one instance-sized element
// each: element [count] is the root, `invTransform` holds the boxes of both children (columns: min 0, max 0, min 1,
// max 1) and offsets.x / .y name them, >= 0 = a node (an element of this buffer), < 0 = ~instance. The hardware
// kernels index instances by number and never get there.
#pragma once

#include "../HE_RENDERING_API.h"
#include "GiBvh.h"

#include <Math/AABB.h>
#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

namespace HE
{
struct GiInstanceTreeNode
{
	glm::mat4 boxes{ 0.0f };
	int32_t   child[2] = { -1, -1 };
};

// One per instance list, main thread only: a list whose boxes did not move keeps its tree.
class HE_RENDERING_API GiInstanceTree
{
public:
	// `boxes` = the world box of each instance, in list order. Never empty for a non-empty list: a single instance
	// still gets a root, the kernels start there.
	const std::vector<GiInstanceTreeNode>& build(const std::vector<AABB>& boxes);

private:
	std::vector<AABB>               m_boxes;
	std::vector<GiInstanceTreeNode> m_nodes;
};

// An instance's world box: its BLAS root's under the instance's transform.
inline AABB giInstanceBox(const GiBvhNode& root, const glm::mat4& transform)
{
	AABB b;
	b.min = root.boundsMin;
	b.max = root.boundsMax;
	return b.transformed(transform);
}

// Puts the tree behind the instances of a backend's own struct (invTransform, nodeOffset, triOffset).
template <class Instance>
void appendGiInstanceTree(std::vector<Instance>& instances, const std::vector<GiInstanceTreeNode>& nodes)
{
	instances.reserve(instances.size() + nodes.size());
	for (const GiInstanceTreeNode& n : nodes)
	{
		Instance e{};
		e.invTransform = n.boxes;
		e.nodeOffset   = n.child[0];
		e.triOffset    = n.child[1];
		instances.push_back(e);
	}
}
} // namespace HE
