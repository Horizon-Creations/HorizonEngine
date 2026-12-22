// What the ray tracing scene has besides the static shadow casters: plants and figures.
//
// Grass that casts no shadow, foliage clusters (one object, thousands of plants) and skinned meshes are no static
// casters, so a mirror showed bare ground and no people, and with GI on a character threw no shadow.
//
//   plants    small meshes that cast no shadow and the instances of foliage clusters, the nearest ones to the camera
//   figures   a skinned mesh cut into pieces of about equal bone weights, each placed by those bones' blended matrix. The
//             pieces are ordinary static meshes, so a BLAS is built once and no vertex is skinned for it. A joint bends in
//             a few steps.
//
// Plants, and figures with Casts Shadow off, are for reflection rays alone: a shadow or probe ray would pay for every
// blade and gain nothing. A casting figure also stops shadow rays, but not the probes' rays: a character walking through
// the probe field would leave a trail of dark probes. GiSeen says which, per instance.
//
// The mask is a screen-space picture, so the GI pre-pass has to draw the figures too, or a character's own pixels read
// the shadow of the ground behind it. It draws the same pieces: what casts and what receives is then one surface.
#pragma once

#include "../HE_RENDERING_API.h"
#include "RenderObject.h"
#include "RenderWorld.h"

#include <Types/UUID.h>
#include <glm/glm.hpp>

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <utility>
#include <vector>

class CommandBuffer;
class ContentManager;

namespace HE
{
// Which rays meet an instance: its last integer (offsets.w), read by the software kernels. OpenGL has it in tint.w.
enum GiSeen : int32_t
{
	kGiSeenFigure        = -1,   // shadow and reflection rays: a casting figure
	kGiSeenAll           = 0,    // the static casters
	kGiSeenMirror        = 1,    // reflection rays only
	kGiSeenMirrorFoliage = 2,    // the same, lit with an upward normal
};
// For an object of GiMirrorObjects.
inline GiSeen giSeenOf(const RenderObject& extra)
{
	return extra.isCluster() ? kGiSeenMirrorFoliage : extra.castsShadow ? kGiSeenFigure : kGiSeenMirror;
}
// The same as instance mask of the hardware ray tracing scene: a probe ray asks for 0x01, a shadow ray for 0x05, a
// reflection ray for all.
inline constexpr uint32_t giInstanceMask(GiSeen s) { return s == kGiSeenAll ? 0x01u : s == kGiSeenFigure ? 0x04u : 0x02u; }

// One per renderer, main thread only.
class HE_RENDERING_API GiMirrorObjects
{
public:
	static constexpr size_t kMaxPlants   = 4096;
	static constexpr float  kPlantRange  = 60.0f;    // metres from the camera
	static constexpr float  kPlantSize   = 4.0f;     // radius: larger is no plant (a water plane, a glass wall)
	static constexpr float  kFigureRange = 100.0f;
	// With GI on, up to here a figure's weights are cut in steps of 1 / kWeightSteps (a MetaHuman body: 529 pieces). Else by
	// the strongest bone alone (82): such a piece sticks out at a bent joint and shades the surface there.
	static constexpr float    kFineRange   = 15.0f;
	static constexpr uint32_t kWeightSteps = 4;

	// Once a frame. Registers the figures' pieces with `cm`: hold no mesh pointer across it. `gi` = the shadow mask is
	// traced: figures cast and stand in the pre-pass. `mirrors` = reflections are. HE_GI_MIRROR_EXTRAS=0 finds none (the A/B).
	void collect(const RenderWorld& rw, ContentManager* cm, bool gi, bool mirrors);
	// All until the next collect(). One entry = one thing to place: isCluster() only says it is a foliage plant.
	// A backend adds the figures behind its casters, then the plants: the casting figures come first, so the shadow and
	// the reflection list have one numbering.
	const RenderWorld&               figures() const { return m_figureWorld; }
	const std::vector<RenderObject>& plants() const { return m_plants; }
	// The figures for the GI pre-pass, to be drawn like the scene's objects. Empty without `gi`.
	const std::vector<uint32_t>&     figureOrder() const { return m_figureOrder; }
	void                             recordFigures(CommandBuffer& out) const;

private:
	using Bones = std::vector<std::pair<uint32_t, uint32_t>>;   // bone, its weight in 1 / kWeightSteps
	struct Section { size_t slot; uint32_t indexOffset, indexCount; };   // the mesh's section, its part of the piece
	struct Piece
	{
		UUID                 mesh;
		Bones                bones;
		std::vector<Section> sections;
	};
	struct Figure
	{
		const void*        source = nullptr;   // the asset's vertices when it was cut: another array = another mesh
		size_t             size   = 0;
		UUID               material;           // the skeletal mesh's own: the pieces have none
		size_t             slots  = 0;         // the mesh's sections
		std::vector<Piece> pieces;
	};
	const Figure& figure(const UUID& skeletalMesh, ContentManager& cm, bool fine);
	void          collectPlants(const RenderWorld& rw);

	std::unordered_map<UUID, Figure> m_figures[2];    // [1] = the fine ones
	std::vector<RenderObject>        m_plants;
	RenderWorld                      m_figureWorld;   // `objects` only
	std::vector<uint32_t>            m_figureOrder;   // by mesh: a crowd of one character is instanced
	glm::vec3                        m_plantsAt{ 0.0f };
	int                              m_plantsAge = -1;   // frames since they were chosen, -1 = never
};
} // namespace HE
