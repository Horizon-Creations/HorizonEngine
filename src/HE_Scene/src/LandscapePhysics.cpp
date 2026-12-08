#include "HorizonScene/LandscapePhysics.h"

#include "HorizonScene/PhysicsWorld.h"

#include <algorithm>
#include <cmath>

namespace HE
{
namespace
{
double distToSquare(double px, double pz, double x0, double z0, double x1, double z1)
{
	const double dx = std::max({ x0 - px, 0.0, px - x1 });
	const double dz = std::max({ z0 - pz, 0.0, pz - z1 });
	return std::sqrt(dx * dx + dz * dz);
}
} // namespace

void LandscapePhysics::update(PhysicsWorld& physics, const LandscapeStore& store, const std::vector<glm::dvec3>& anchors, const glm::dvec3& origin,
                              float heightMinM, float heightScaleM)
{
	const LandscapeTileSource& src = store.source();
	const LandscapeGeometry& g = src.geometry();
	const double tileM = g.tileM, keep = static_cast<double>(m_config.radius) * m_config.keepFactor;
	const int tx = src.tilesX(), tz = src.tilesZ();

	// distance of a tile to the nearest anchor
	const auto distOf = [&](int x, int z) {
		double d = 1e300;
		for (const glm::dvec3& a : anchors) d = std::min(d, distToSquare(a.x, a.z, x * tileM, z * tileM, (x + 1) * tileM, (z + 1) * tileM));
		return d;
	};

	// 1. ground that no anchor needs any more; and ground whose tile has other content since it was built (an edit,
	// LandscapeStore::serial), which is built again below. While such a tile is being read again (serial 0) the old ground
	// stays, so nothing on it falls through.
	std::vector<std::pair<double, LandscapeTileKey>> want;
	for (auto it = m_fields.begin(); it != m_fields.end();)
	{
		const double d = distOf(it->second.key.x, it->second.key.z);
		if (d > keep)
		{
			physics.removeGroundField(it->first);
			it = m_fields.erase(it);
			++m_stats.removed;
			continue;
		}
		if (const uint64_t now = store.serial(it->second.key); now != 0 && now != it->second.serial) want.emplace_back(d, it->second.key);
		++it;
	}

	// 2. ground that is wanted and not there: nearest first, within the budget
	for (const glm::dvec3& a : anchors)
	{
		const int x0 = std::max(0, static_cast<int>(std::floor((a.x - m_config.radius) / tileM)));
		const int x1 = std::min(tx - 1, static_cast<int>(std::floor((a.x + m_config.radius) / tileM)));
		const int z0 = std::max(0, static_cast<int>(std::floor((a.z - m_config.radius) / tileM)));
		const int z1 = std::min(tz - 1, static_cast<int>(std::floor((a.z + m_config.radius) / tileM)));
		for (int z = z0; z <= z1; ++z)
			for (int x = x0; x <= x1; ++x)
			{
				const LandscapeTileKey k{ x, z };
				if (m_fields.count(pack(k))) continue;
				const double d = distOf(x, z);
				if (d <= m_config.radius) want.emplace_back(d, k);
			}
	}
	std::sort(want.begin(), want.end(), [](const auto& a, const auto& b) {
		if (a.first != b.first) return a.first < b.first;
		return a.second.z != b.second.z ? a.second.z < b.second.z : a.second.x < b.second.x;
	});
	want.erase(std::unique(want.begin(), want.end(), [](const auto& a, const auto& b) { return a.second == b.second; }), want.end());

	size_t built = 0;
	const int level = std::max(0, m_config.level);
	std::vector<float> heights;
	for (const auto& [d, key] : want)
	{
		if (built >= m_config.maxBuildsPerUpdate) { ++m_stats.deferred; continue; }
		const LandscapeStore::TilePtr tile = store.tile(key);
		if (!tile || level >= static_cast<int>(tile->heights.size())) { ++m_stats.deferred; continue; }   // not in memory yet
		const uint32_t n = static_cast<uint32_t>(g.heightDim(level));
		const std::vector<uint16_t>& h16 = tile->heights[static_cast<size_t>(level)];
		heights.resize(h16.size());
		const float k = heightScaleM / 65535.0f;
		for (size_t i = 0; i < h16.size(); ++i) heights[i] = static_cast<float>(h16[i]) * k;
		const float step = g.tileM / static_cast<float>(n - 1);
		const glm::vec3 corner(static_cast<float>(key.x * tileM - origin.x), static_cast<float>(heightMinM - origin.y),
		                       static_cast<float>(key.z * tileM - origin.z));
		// A field built again takes the place of the old one (a key is used once, PhysicsWorld::addGroundField).
		if (m_fields.erase(pack(key)) != 0) { physics.removeGroundField(pack(key)); ++m_stats.removed; }
		if (physics.addGroundField(pack(key), heights.data(), n, corner, step, step, m_config.reportAs))
		{
			m_fields.emplace(pack(key), Field{ key, store.serial(key) });
			++m_stats.built;
			++built;
		}
		else ++m_stats.failed;
	}
	m_stats.fields = m_fields.size();
}

void LandscapePhysics::clear(PhysicsWorld& physics)
{
	for (const auto& [packed, field] : m_fields) physics.removeGroundField(packed);
	m_stats.removed += m_fields.size();
	m_fields.clear();
	m_stats.fields = 0;
}

bool LandscapePhysics::holdsAt(const glm::vec3& worldPosition, const glm::dvec3& origin, const LandscapeStore& store) const
{
	const LandscapeTileSource& src = store.source();
	const double tileM = src.geometry().tileM;
	const double ax = static_cast<double>(worldPosition.x) + origin.x, az = static_cast<double>(worldPosition.z) + origin.z;
	if (ax < 0.0 || az < 0.0 || ax >= src.tilesX() * tileM || az >= src.tilesZ() * tileM) return false;
	const LandscapeTileKey key{ static_cast<int>(std::floor(ax / tileM)), static_cast<int>(std::floor(az / tileM)) };
	return m_fields.count(pack(key)) == 0;
}

} // namespace HE
