// The tree over the software GI kernels' instances (HorizonRendering/GiInstanceTree.h): walked as the kernels walk it,
// it must find exactly the instances a plain loop finds.
#include <doctest.h>

#include <HorizonRendering/GiInstanceTree.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <string>

namespace
{
struct Inst { glm::mat4 invTransform{ 0.0f }; int32_t nodeOffset = 0, triOffset = 0; };

bool slab(const glm::vec3& lo, const glm::vec3& hi, const glm::vec3& o, const glm::vec3& invD, float tMin, float tMax, float& tN)
{
	const glm::vec3 a = (lo - o) * invD, b = (hi - o) * invD, mn = glm::min(a, b), mx = glm::max(a, b);
	tN = std::max(std::max(mn.x, mn.y), std::max(mn.z, tMin));
	return tN <= std::min(std::min(mx.x, mx.y), std::min(mx.z, tMax));
}

// giTreeHit + the kernels' loop, line for line; an instance is "hit" at the entry of its own box.
int closest(const std::vector<Inst>& buf, const std::vector<HE::AABB>& boxes, int count, glm::vec3 o, glm::vec3 d, float tMax, int& visited)
{
	const glm::vec3 invD = 1.0f / d;
	int todo[32], n = 0, best = -1;
	float bestT = tMax;
	if (count > 0) todo[n++] = count;
	while (n > 0)
	{
		int i = todo[--n];
		if (i >= 0)
		{
			const glm::mat4& b = buf[static_cast<size_t>(i)].invTransform;
			const glm::ivec2 c(buf[static_cast<size_t>(i)].nodeOffset, buf[static_cast<size_t>(i)].triOffset);
			float na, nb;
			const bool hitA = slab(b[0], b[1], o, invD, 0.0f, bestT, na), hitB = slab(b[2], b[3], o, invD, 0.0f, bestT, nb);
			const glm::ivec2 next = hitA && hitB ? (na < nb ? glm::ivec2(c.y, c.x) : c) : hitA ? glm::ivec2(c.x) : glm::ivec2(c.y);
			REQUIRE(n < 31);
			if (hitA || hitB) { todo[n++] = next.x; if (hitA && hitB) todo[n++] = next.y; }
			continue;
		}
		i = ~i;
		++visited;
		float t;
		if (slab(boxes[static_cast<size_t>(i)].min, boxes[static_cast<size_t>(i)].max, o, invD, 0.0f, bestT, t)) { bestT = t; best = i; }
	}
	return best;
}
} // namespace

TEST_CASE("GI instance tree: finds what a loop over all instances finds, and asks far fewer")
{
	std::mt19937 rng(7);
	std::uniform_real_distribution<float> pos(-200.0f, 200.0f), size(0.0f, 4.0f), dir(-1.0f, 1.0f);
	for (const int count : { 0, 1, 2, 3, 17, 5000 })
	{
		std::vector<HE::AABB> boxes(static_cast<size_t>(count));
		for (HE::AABB& b : boxes)
		{
			b.expand(glm::vec3(pos(rng), pos(rng) * 0.05f, pos(rng)));
			b.expand(b.min + glm::vec3(size(rng), size(rng), size(rng)));
		}
		if (count > 2) boxes[1] = boxes[2];                       // two on the same spot
		if (count > 3) boxes[3].max.y = boxes[3].min.y;           // and a flat one
		HE::GiInstanceTree tree;
		std::vector<Inst> buf(boxes.size());
		HE::appendGiInstanceTree(buf, tree.build(boxes));
		CHECK(buf.size() == static_cast<size_t>(count + std::max(count - 1, count > 0 ? 1 : 0)));

		int visited = 0;
		for (int r = 0; r < 300; ++r)
		{
			const glm::vec3 o(pos(rng), pos(rng) * 0.05f, pos(rng)), d = glm::normalize(glm::vec3(dir(rng), dir(rng) * 0.2f, dir(rng)) + glm::vec3(1e-4f));
			int best = -1;
			float bestT = 1000.0f;
			for (int i = 0; i < count; ++i)
			{
				float t;
				if (slab(boxes[static_cast<size_t>(i)].min, boxes[static_cast<size_t>(i)].max, o, 1.0f / d, 0.0f, bestT, t) && t < bestT) { bestT = t; best = i; }
			}
			const int got = closest(buf, boxes, count, o, d, 1000.0f, visited);
			CHECK((got < 0) == (best < 0));
			if (got >= 0 && best >= 0)
			{
				float a = 0.0f, b = 0.0f;   // the same distance: of two in one spot either will do
				slab(boxes[static_cast<size_t>(got)].min, boxes[static_cast<size_t>(got)].max, o, 1.0f / d, 0.0f, 1000.0f, a);
				slab(boxes[static_cast<size_t>(best)].min, boxes[static_cast<size_t>(best)].max, o, 1.0f / d, 0.0f, 1000.0f, b);
				CHECK(a == doctest::Approx(b));
			}
		}
		if (count == 5000) CHECK(visited / 300 < 60);
		// Nothing moved: the same tree. Something did: a new one.
		if (count == 5000)
		{
			const int32_t before = tree.build(boxes)[0].child[0];
			CHECK(tree.build(boxes)[0].child[0] == before);
			const float edge = tree.build(boxes)[0].boxes[1].x;
			for (HE::AABB& b : boxes) { b.min.x += 50.0f; b.max.x += 50.0f; }
			CHECK(tree.build(boxes)[0].boxes[1].x == doctest::Approx(edge + 50.0f));
		}
	}
}

TEST_CASE("GI kernels: no copy walks the instances one by one any more")
{
	const std::string root = (std::filesystem::path(__FILE__).parent_path().parent_path() / "src" / "HE_Rendering").string() + "/";
	if (!std::filesystem::exists(root)) { MESSAGE("renderer sources not found - skipped"); return; }
	for (const char* f : { "src/Backends/D3D_Shared/HlslSources.h", "src/Backends/OpenGL/OpenGLRenderer.cpp",
	                       "src/Backends/Metal/MetalRenderer.mm", "shaders/gi_shadow.comp", "shaders/gi_probe.comp", "shaders/gi_refl.comp" })
	{
		std::ifstream in(root + f, std::ios::binary);
		std::stringstream s;
		s << in.rdbuf();
		const std::string text = s.str();
		const std::string name(f);
		REQUIRE_MESSAGE(!text.empty(), name);
		CHECK_MESSAGE(text.find("giTreeHit(") != std::string::npos, name);
		for (const char* loop : { "i < uGiCount.x", "i < uGiInstanceCount", "i < instCount" })
			CHECK_MESSAGE(text.find(loop) == std::string::npos, name);
	}
}
