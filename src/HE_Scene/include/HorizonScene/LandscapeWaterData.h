#pragma once
#include "HorizonScene/WaterField.h"

#include <glm/glm.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace HE
{

// ── The bodies of water of a tile landscape (Thema 326, step 3c) ─────────────────
// A tile stores, per cell, how much of it is water and WHICH body owns it (LandscapeTile::waterOwner, a u16). A lake across four tiles must
// be one body with one level, and the single landscape's ids are per terrain, so the ids of a tile landscape are global: this table, in the
// pack, says what each id is. Id 0 is "no body". Only what the water needs to be a lake is here: id, level, physics, the look from below and
// the tessellation settings. The editor state of a water::Body (its polygon, the bed it dug, the spline it came from) is not part of a pack.
//
// `level` is the surface in ABSOLUTE metres. The terrain a tile (or a region of tiles) is turned into sits at y = 0 with absolute heights
// (LandscapeTileTerrain.h), so a body's terrain-local level and its absolute level are the same number.
struct LandscapeWaterBody
{
	uint16_t                          id = 0;
	float                             level = 0.0f;
	water::BodyPhysics                physics;
	water::UnderwaterFogParams        underwaterFog;
	water::UnderwaterCausticsParams   underwaterCaustics;
	water::TessellationParams         tessellation;

	// ── Version 2: what a lake and a stream are beyond their cells (topic 355 step 8). A table without any of it is written as version 1.
	// `polygon` is the outline the lake's cells were last laid from, in ABSOLUTE metres (a region terrain's water::Body has it relative to
	// the region's centre: landscapeBodyFromTable / landscapeBodyToTable). The ground patches of a water::Body are not here:
	// shortcut: a lake's bed is dug again under a moved outline but the old bed is not lifted, and "Close Bed" only closes what the
	// same editing region dug; store the patches per tile when that is missed.
	HE::UUID                sourceSpline{};
	bool                    flowAuto = false;
	bool                    stream = false;
	float                   streamDepth = 0.3f;
	water::BrushBedParams   brushBed;
	bool                    digsBed = false;
	float                   dugDepth = 0.0f, dugBank = 0.0f;
	std::vector<glm::dvec2> polygon;

	bool hasEditorState() const
	{
		return sourceSpline != HE::UUID{} || flowAuto || stream || brushBed.enabled || digsBed || !polygon.empty();
	}
};

// A table row as the body of a region terrain centred on (centreX, centreZ), and back. `to` keeps the row's id and writes everything else.
water::Body landscapeBodyFromTable(const LandscapeWaterBody& row, double centreX, double centreZ);
void        landscapeBodyToTable(const water::Body& body, double centreX, double centreZ, LandscapeWaterBody& row);
// Everything a pack saves of the two rows is the same.
bool        landscapeWaterBodyEq(const LandscapeWaterBody& a, const LandscapeWaterBody& b);

struct LandscapeWaterTable
{
	std::vector<LandscapeWaterBody> bodies;
	// The landscape-wide settings of water::Field.
	bool  clipToGround = true;
	float shoreOvershoot = water::kDefaultShoreOvershoot;
	bool  tessellation = false;
	// Version 2: the lowest id a new body may take, 0 for "above every row". A row that left the table can still own cells in tiles
	// no region held then (Clear All Water, a lake wider than its region), so its id is never given out again
	// (LandscapeEditSource::setWaterTable raises this; landscapeRegionTerrain starts the next body there).
	uint16_t nextId = 0;

	const LandscapeWaterBody* find(uint16_t id) const
	{
		for (const LandscapeWaterBody& b : bodies)
			if (b.id == id) return &b;
		return nullptr;
	}
};

// Little endian:
//   u32 magic 'HLW1' (0x31574c48)  u32 version (1)  u32 byteSize (of the whole table, this header included)
//   u8 clipToGround  f32 shoreOvershoot  u8 tessellation  u32 count
//   per body: u16 id  f32 level
//             u8 physics.enabled  f32 density  f32 linearDrag  f32 angularDrag  f32 flow.x  f32 flow.y  f32 splash
//             f32 fog.shallowColor[3]  f32 fog.deepColor[3]  f32 fog.density  f32 fog.falloff
//             f32 caustics.intensity  f32 caustics.scale  f32 caustics.speed  f32 caustics.depth
//             f32 tessellation.height  f32 tessellation.shoreWidth                                  -> 87 bytes a body, 22 before the first
// Version 2 has, after the last body, one record per body in the same order:
//   u64 sourceSpline.hi  u64 sourceSpline.lo  u8 flags (1 flowAuto, 2 stream, 4 brushBed.enabled, 8 digsBed)  f32 streamDepth
//   f32 brushBed.maxDepth  f32 brushBed.slope  f32 brushBed.roughness  f32 dugDepth  f32 dugBank  u32 points  per point: f64 x  f64 z
// and after the last record: u16 nextId
// A reader refuses a wrong magic or version, a byteSize that does not match the blob, a count the blob cannot hold, an id of 0 or twice,
// and a level that is not a number; the settings are held to their bounds (water::clamp...).
constexpr uint32_t kLandscapeWaterMagic = 0x31574c48u;
constexpr uint32_t kLandscapeWaterVersion = 2;   // 1 is still read, and written for a table without lakes or streams
constexpr size_t   kLandscapeWaterHeaderBytes = 12;
constexpr size_t   kLandscapeWaterBodyBytes = 87;

std::vector<uint8_t> encodeLandscapeWaterTable(const LandscapeWaterTable& table);
bool decodeLandscapeWaterTable(const uint8_t* data, size_t size, LandscapeWaterTable& out, std::string* error = nullptr);

} // namespace HE
