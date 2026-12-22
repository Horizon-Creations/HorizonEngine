// What only a REFLECTION ray meets: the plants and figures that are not in the ray tracing scene.
//
// That scene is the shadow casters. Grass that casts no shadow, foliage clusters (one object, thousands of plants) and
// skinned meshes are not in it, so a mirror showed bare ground and no people. They are handed to the reflection kernels
// alone: a shadow or probe ray would pay for every blade and gain nothing.
//
//   plants    small meshes that cast no shadow and the instances of foliage clusters, the nearest ones to the camera
//   figures   a skinned mesh cut into one rigid piece per bone, each placed by its bone's matrix. The pieces are ordinary
//             static meshes, so a BLAS is built once and no vertex is skinned for it. A joint overlaps instead of bending.
//
// A backend adds them BEHIND its shadow casters, in the reflection kernel's instance list only.
#pragma once

#include "../HE_RENDERING_API.h"
#include "RenderObject.h"

#include <Types/UUID.h>
#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

class ContentManager;
class RenderWorld;

namespace HE
{
// Instance masks of the hardware ray tracing scene: a shadow or probe ray asks for kGiMaskScene, a reflection ray for all.
inline constexpr uint32_t kGiMaskScene  = 0x01;
inline constexpr uint32_t kGiMaskMirror = 0x02;

// One per renderer, main thread only.
class HE_RENDERING_API GiMirrorObjects
{
public:
	static constexpr size_t kMaxPlants   = 4096;
	static constexpr float  kPlantRange  = 60.0f;    // metres from the camera
	static constexpr float  kPlantSize   = 4.0f;     // radius: larger is no plant (a water plane, a glass wall)
	static constexpr float  kFigureRange = 100.0f;

	// Once a frame. Registers the figures' pieces with `cm`: hold no mesh pointer across it. HE_GI_MIRROR_EXTRAS=0 finds
	// none (the A/B).
	void collect(const RenderWorld& rw, ContentManager* cm);
	// Until the next collect(). One entry = one thing to place: isCluster() only says it is a foliage plant.
	const std::vector<RenderObject>& objects() const { return m_all; }

private:
	struct Piece
	{
		UUID                       mesh;
		uint32_t                   bone = 0;
		std::vector<RenderSection> ranges;   // of each of the mesh's sections, in the piece's index buffer
	};
	struct Figure
	{
		const void*        source = nullptr;   // the asset's vertices when it was cut: another array = another mesh
		size_t             size   = 0;
		std::vector<Piece> pieces;
	};
	const Figure& figure(const UUID& skeletalMesh, ContentManager& cm);
	void          collectPlants(const RenderWorld& rw);

	std::unordered_map<UUID, Figure> m_figures;
	std::vector<RenderObject>        m_plants, m_all;
	glm::vec3                        m_plantsAt{ 0.0f };
	int                              m_plantsAge = -1;   // frames since they were chosen, -1 = never
};
} // namespace HE
