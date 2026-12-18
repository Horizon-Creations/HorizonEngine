#pragma once
#include "../HE_RENDERING_API.h"
#include <Renderer/IRenderer.h>
#include <Math/Math.h>

// ─── Backend-agnostic sky constant block ──────────────────────────────────────
// Every backend used to re-translate the same ~40 EnvironmentSettings fields into
// its own sky constant buffer by hand — five hand-maintained mappings that could
// (and did) drift; D3D11/D3D12 both had the cloud wind's Z sign inverted. The
// layout mirrors the MSL SkyParams struct (mat4 + 19 float4) because that is the
// richest of the five; backends whose sky shader takes a smaller constant buffer
// read the named fields they need out of this instead of memcpy'ing the whole
// thing (Vulkan, D3D11 and D3D12 all do that — their UBO/CB is a subset).
//
// STATE OF THE MIGRATION — 4 of 5 backends translate through this, and four
// copy the struct wholesale:
//   Metal   memcpy of the whole struct (the layout IS the MSL SkyParams).
//   Vulkan, memcpy of the whole struct when the sky pass runs the GL sky
//   D3D11,  compiled through he::shaderc (HorizonRendering/SkyShaderSource.h:
//   D3D12   kSkyVulkanPrelude declares this layout as its uniform block /
//           cbuffer; tests/test_sky_shader.cpp checks the field order). Their
//           FALLBACK shaders (no cross-compiler, or a failed compile) still take
//           a smaller block, and only then are named fields read out: Vulkan 15
//           into SkyUBOData, D3D11 12 into SkyCB, D3D12 those 12 plus the nebula
//           pair (each backend's drawSky, gated on its skyFullModel flag).
//   OpenGL  DOES NOT. Its sky program uses loose uniforms, not a UBO, so there is
//           no POD to memcpy into — each field must be pushed with its own
//           glUniform* call against a cached location. It therefore still maps
//           its ~54 sky uniforms by hand, in the
//           `if (m_skyProgram && GetEnvironment().skyEnabled)` block of
//           OpenGLRenderer::DrawScene. A NEW FIELD MUST BE ADDED THERE TOO or it
//           silently has no effect on OpenGL.
namespace HE
{

// Cloud drift vector from the user's wind controls.
//
// windDirection is the compass direction the clouds drift TOWARD (degrees, 0 =
// toward -Z / north, increasing clockwise); windSpeed scales the rate. The 0.025
// factor turns the UI speed into world-units/sec — without it the clouds scroll
// ~40x too fast.
//
// The result is a world-space vector and is NOT clip-space dependent: every
// backend's sky shader uses it the same way (`pos * kCloudScale + drift`, with the drift
// being this vector integrated over time, see CloudDrift), so no backend may flip a
// component for its own NDC convention.
HE_RENDERING_API glm::vec3 CloudWindVector(const IRenderer::EnvironmentSettings& env);

// The wind integrated over time: where the clouds have been carried to, as a world-space
// offset. Position = pos * scale + offset, which is `wind * time` for a wind that never
// changes and stays continuous when it does (the old `wind * time` jumped by
// (new wind - old wind) * time the moment a slider moved).
//
// advance() may be called any number of times per frame: a call at the same clock moves
// nothing, so the sky pass, the cloud-shadow pass and the quarter-res cloud pre-pass of one
// frame read one value (a call with an earlier clock moves nothing). The first call starts at
// wind * time, so a scene that opens with a constant wind looks exactly as it did before. The state is double: a float offset would
// swallow a 16 ms step once it is a few hundred units away.
class CloudDrift
{
public:
	glm::vec3 advance(const glm::vec3& wind, double time)
	{
		if (!m_started)
		{
			m_started = true;
			m_time    = time;
			m_offset  = glm::dvec3(wind) * time;
		}
		else if (time > m_time)
		{
			m_offset += glm::dvec3(wind) * (time - m_time);
			m_time    = time;
		}
		// An earlier (or equal) clock moves nothing and is not remembered: two passes whose
		// clocks differ by a millisecond must not re-integrate that millisecond every frame.
		return glm::vec3(m_offset);
	}
	void reset() { *this = CloudDrift(); }

private:
	bool       m_started = false;
	double     m_time    = 0.0;
	glm::dvec3 m_offset  = glm::dvec3(0.0);
};

// The process-wide drift every backend reads (BuildSkyFrameParams, and OpenGL's loose
// uniforms). With the sky clock pinned (HE_SKY_TIME / HE_DUMP_SKYTIME, headless dumps) it
// is the closed form wind * time, so a pinned frame does not depend on what ran before it.
HE_RENDERING_API glm::vec3 CloudDriftOffset(const glm::vec3& wind, float time);

// The view-projection the sky reconstructs its view rays from: the camera's ROTATION only. The sky shader reads nothing but
// directions (normalize(far point - near point); the cloud and star fields, the 3D clouds' parallax comes from cameraPos), and with
// the camera's translation inside the matrix its float inverse lost them far from the world origin: a camera flying 60 m a frame
// 38 km out made the dome clouds jump 20-50 px back and forth every frame. Invert THIS (after any TAA jitter) for invViewProj.
inline glm::mat4 SkyViewProj(const glm::mat4& proj, const glm::mat4& view) { return proj * glm::mat4(glm::mat3(view)); }

// Per-frame values the environment cannot supply (camera/time/resource state).
struct SkyFrameInputs
{
	glm::mat4 invViewProj    = glm::mat4(1.0f);
	glm::vec3 sunDir         = glm::vec3(0.0f, 1.0f, 0.0f); // direction TOWARD the sun
	glm::vec3 cameraPos      = glm::vec3(0.0f);
	// HorizonWorld::origin (RenderWorld::worldOrigin): the sky gets the camera's ABSOLUTE position, so a floating-
	// origin shift moves no cloud, cloud shadow or aurora (they are anchored to the world, not to the local origin).
	glm::dvec3 worldOrigin   = glm::dvec3(0.0);
	float     time           = 0.0f;   // animation clock, seconds
	bool      hasMoonTexture = false;  // a moon texture is bound (else the disk is flat-shaded)
	// True when the sky pass should composite the quarter-res cloud pre-pass
	// buffer instead of raymarching clouds inline. NOT simply env.lowResClouds:
	// the pre-pass target may be missing, and the pre-pass itself always passes
	// true. See the star2.z note below.
	bool      lowResClouds   = false;
};

// std140/MSL-compatible POD. Field comments give the packing; the sky shaders
// index these by name (p.star2.y etc.), so the ORDER is part of the contract.
struct SkyFrameParams
{
	glm::mat4 invViewProj = glm::mat4(1.0f);
	glm::vec4 sunDir      = glm::vec4(0.0f, 1.0f, 0.0f, 0.0f); // xyz = toward sun, w = has-moon flag
	glm::vec4 sunColor    = glm::vec4(1.0f);                   // xyz = sun colour, w = lunar phase
	glm::vec4 params      = glm::vec4(0.0f); // x = timeOfDay (cloud scroll), y = coverage, z = wall-clock time, w = aurora
	glm::vec4 nebulaColor = glm::vec4(0.36f, 0.60f, 1.00f, 0.5f); // xyz = colour, w = nebula intensity
	glm::vec4 auroraColor = glm::vec4(0.25f, 0.95f, 0.50f, 0.6f); // xyz = colour, w = milky-way intensity
	glm::vec4 wind        = glm::vec4(0.0f); // xyz = horizontal cloud drift (world units / s); w = lightning flash
	// ── Night-sky / cloud overhaul ──────────────────────────────────────────
	glm::vec4 cameraPos      = glm::vec4(0.0f);                      // xyz = camera world pos, w = cloudMode (0 dome / 1 3D)
	glm::vec4 cloud          = glm::vec4(200.0f, 1.0f, 0.6f, 0.0f);  // height, density, fluffiness, contrailAmount
	glm::vec4 cloudTint      = glm::vec4(1.0f, 1.0f, 1.0f, 0.0f);    // xyz = tint, w = cirrusAmount
	glm::vec4 cirrus         = glm::vec4(0.0f, 0.18f, 0.4f, 0.0f);   // cirrusSeed, auroraHeight, auroraFragmentation, nebulaSeed
	glm::vec4 nebulaColor2   = glm::vec4(1.00f, 0.60f, 0.28f, 1.0f); // xyz = colour 2, w = nebula quality 0/1/2
	glm::vec4 nebulaColor3   = glm::vec4(0.90f, 0.30f, 0.16f, 0.0f); // xyz = colour 3, w = god-ray strength
	glm::vec4 auroraColorTop = glm::vec4(0.62f, 0.26f, 0.95f, 0.0f); // xyz = aurora top colour, w = meteor frequency
	glm::vec4 starColor      = glm::vec4(1.0f, 1.0f, 1.0f, 1.0f);    // xyz = tint, w = brightness
	glm::vec4 star           = glm::vec4(1.0f, 0.5f, 0.5f, 1.0f);    // size, sizeVariation, density, glow
	// x = starTwinkle, y = cloudQuality, z = composite the low-res cloud buffer,
	// w = rainAmount (drives the rainbow). z/w are read ONLY by the full sky
	// fragment shader; the quarter-res cloud pre-pass shader ignores both.
	glm::vec4 star2          = glm::vec4(0.6f, 0.0f, 0.0f, 0.0f);
	// x = nebulaCoverage, y = cloudStyle (0 Classic / 1 Realistic),
	// z = cloudInterShadows (0/1), w = cloudEvolution (shape-evolution speed).
	glm::vec4 neb2           = glm::vec4(0.5f, 1.0f, 1.0f, 1.0f);
	// xyz = how far the wind has carried the clouds so far (world units, horizontal), w = dome cloud
	// height (EnvironmentSettings::cloudDomeHeight, a multiplier on the dome's noise projection).
	// This is the wind INTEGRATED over time (CloudDrift), not wind * time: the clouds sit at
	// pos * scale + drift, so a changed wind speed or direction bends the motion from now on
	// instead of teleporting every cloud by (new - old) * time. `wind` above stays the
	// velocity, which the cloud-top shear needs.
	glm::vec4 drift          = glm::vec4(0.0f);
	// x = cloudType (0..4: the Realistic 3D layer's cell size and height profile, see EnvironmentSettings),
	// read only by the Realistic cloud functions; 0 is the picture before cloud types existed.
	// yzw = the season's sky tint minus one (EnvironmentSettings::skyTint; 0 = no tint).
	glm::vec4 shape          = glm::vec4(0.0f);
};
// Byte layout must stay identical to the MSL SkyParams (mat4 + 19 x float4): the
// whole struct is uploaded with a single setFragmentBytes/memcpy. Guard against
// silent drift.
static_assert(sizeof(SkyFrameParams) == 64 + 19 * 16, "SkyFrameParams must match the MSL SkyParams layout (368 bytes)");

// The cloud-shadow map's region (Metal and OpenGL EncodeCloudShadow): ±30 cloud heights around where the deck projects
// onto the receivers along `toward`, texel-snapped in ABSOLUTE coordinates. `fieldOrigin` (absolute XZ) is where the
// map pass samples the cloud field; `origin` (local XZ) and `midY` (local) are what the receivers sample it with. A
// floating-origin shift then changes neither the shadows nor where they fall.
struct CloudShadowRegion { glm::vec2 fieldOrigin{ 0.0f }, origin{ 0.0f }; float size = 1.0f, midY = 0.0f; };
HE_RENDERING_API CloudShadowRegion cloudShadowRegion(const glm::vec3& cameraPos, const glm::dvec3& worldOrigin,
                                                     const glm::vec3& toward, float cloudHeight, float groundY, int mapSize);

// EnvironmentSettings → sky-constants translation for the four backends listed at
// the top of this header. OpenGL is NOT one of them — see that note.
HE_RENDERING_API SkyFrameParams BuildSkyFrameParams(const IRenderer::EnvironmentSettings& env,
                                                    const SkyFrameInputs&                 in);

} // namespace HE
