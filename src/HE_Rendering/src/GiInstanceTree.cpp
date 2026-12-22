#include "HorizonRendering/GiInstanceTree.h"

#include <Diagnostics/Profiler.h>

#include <algorithm>
#include <cstring>
#include <numeric>

namespace HE
{
namespace
{
struct Builder
{
	const std::vector<AABB>&         boxes;
	std::vector<GiInstanceTreeNode>& nodes;
	std::vector<glm::vec3>           centers;
	std::vector<uint32_t>            order;

	AABB bounds(size_t first, size_t count) const
	{
		AABB b;
		for (size_t i = first; i < first + count; ++i) b.expand(boxes[order[i]]);
		// Room for rounding: the triangle is tested in object space, its box was carried into world space. A flat box
		// (a floor) also needs a thickness for the slab test.
		const glm::vec3 pad = glm::vec3(1e-3f) + 1e-6f * glm::max(glm::abs(b.min), glm::abs(b.max));
		b.min -= pad;
		b.max += pad;
		return b;
	}

	// The subtree over order[first, first + count): what its parent stores as the child's name.
	int32_t subtree(size_t first, size_t count)
	{
		if (count == 1) return ~static_cast<int32_t>(order[first]);
		glm::vec3 lo = centers[order[first]], hi = lo;
		for (size_t i = first + 1; i < first + count; ++i)
		{
			lo = glm::min(lo, centers[order[i]]);
			hi = glm::max(hi, centers[order[i]]);
		}
		const glm::vec3 e = hi - lo;
		const glm::length_t axis = e.x >= e.y && e.x >= e.z ? 0 : e.y >= e.z ? 1 : 2;
		const size_t half = count / 2;
		std::nth_element(order.begin() + static_cast<std::ptrdiff_t>(first), order.begin() + static_cast<std::ptrdiff_t>(first + half),
		                 order.begin() + static_cast<std::ptrdiff_t>(first + count),
		                 [&](uint32_t a, uint32_t b) { return centers[a][axis] < centers[b][axis]; });
		return node(first, half, first + half, count - half);
	}

	int32_t node(size_t firstA, size_t countA, size_t firstB, size_t countB)
	{
		const size_t at = nodes.size();
		nodes.emplace_back();
		const AABB a = bounds(firstA, countA), b = bounds(firstB, countB);
		nodes[at].boxes = glm::mat4(glm::vec4(a.min, 0.0f), glm::vec4(a.max, 0.0f), glm::vec4(b.min, 0.0f), glm::vec4(b.max, 0.0f));
		const int32_t ca = subtree(firstA, countA), cb = subtree(firstB, countB);
		nodes[at].child[0] = ca;
		nodes[at].child[1] = cb;
		return static_cast<int32_t>(boxes.size() + at);
	}
};
} // namespace

const std::vector<GiInstanceTreeNode>& GiInstanceTree::build(const std::vector<AABB>& boxes)
{
	static_assert(sizeof(AABB) == 24, "compared as bytes");
	if (boxes.size() == m_boxes.size() && !boxes.empty()
	    && std::memcmp(boxes.data(), m_boxes.data(), boxes.size() * sizeof(AABB)) == 0) return m_nodes;
	HE_PROFILE_SCOPE_N("GiInstanceTree::build");
	m_boxes = boxes;
	m_nodes.clear();
	if (boxes.empty()) return m_nodes;
	m_nodes.reserve(boxes.size());
	Builder b{ m_boxes, m_nodes, {}, std::vector<uint32_t>(boxes.size()) };
	b.centers.reserve(boxes.size());
	for (const AABB& x : m_boxes) b.centers.push_back(x.center());
	std::iota(b.order.begin(), b.order.end(), 0u);
	if (boxes.size() > 1) { b.subtree(0, boxes.size()); return m_nodes; }
	// One instance: a root whose second child is a point no ray reaches (an inverted box would be hit by the slab test).
	GiInstanceTreeNode root;
	const AABB one = b.bounds(0, 1);
	root.boxes = glm::mat4(glm::vec4(one.min, 0.0f), glm::vec4(one.max, 0.0f), glm::vec4(1e30f), glm::vec4(1e30f));
	m_nodes.push_back(root);
	return m_nodes;
}
} // namespace HE
