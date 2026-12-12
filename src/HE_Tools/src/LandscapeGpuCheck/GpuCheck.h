#pragma once
#include <Renderer/LandscapeRenderFrame.h>
#include <glm/glm.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// The two halves of landscape_gpu_check: one backend renders a LandscapeRenderFrame offscreen (colour + depth), the checker (main.cpp)
// compares the result with the geometry it knows. A backend keeps its images between render() calls, like the renderer does.
namespace gpucheck
{
// An albedo texture array for the world-UV ground: `layers` slices of size x size RGBA8, no mips (the same on every backend).
struct TexArray
{
	int size = 0, layers = 0;
	std::vector<uint8_t> rgba;
};

struct RenderIn
{
	int       width = 0, height = 0;
	glm::mat4 viewProj{ 1.0f };           // origin-relative world to the backend's clip space
	glm::mat4 proj{ 1.0f }, view{ 1.0f }; // its two halves (GL convention): Metal and Vulkan rasterise reversed-Z like their scene passes
	glm::dvec3 origin{ 0.0 };
	bool      depthIsNdc = false;         // the depth buffer holds the GL ndc z (-1..1) rather than window depth 0..1 (the Metal scene pass's convention)
	glm::vec3 sunDir{ 0.45f, 0.80f, 0.55f };
	glm::vec3 sunColor{ 1.0f, 0.95f, 0.85f };
	glm::vec3 ambient{ 0.12f, 0.14f, 0.18f };
	glm::vec4 clear{ 0.5f, 0.7f, 1.0f, 1.0f };
	bool      timing = false;             // fill RenderOut::providerMs / encodeMs / gpuMs (and skip the read-back)
	const TexArray* normal = nullptr;     // the group's normal and mask arrays, the same way (RGBA8, 4 slices)
	const TexArray* mask = nullptr;
	const TexArray* albedo = nullptr;     // given: the frame's world-UV ground uses it (when the frame names an array); null: flat colours
	HE::LandscapeProvider provider;
};

// A reversed-Z depth (near 1, far 0; ClipSpace.h's reversedZProjection of `proj`) as the GL ndc z the checks read (-1..1);
// nothing drawn (0) becomes 1, the far plane.
inline float glNdcFromReversedZ(const glm::mat4& proj, float d)
{
	if (d <= 0.0f) return 1.0f;
	const double a = proj[2][2], b = proj[3][2], n = b / (a - 1.0), f = n * (a - 1.0) / (a + 1.0);
	const double negZ = f * n / (static_cast<double>(d) * (f - n) + n);   // the eye distance along -z
	return static_cast<float>((a * -negZ + b) / negZ);
}

struct RenderOut
{
	int width = 0, height = 0;
	std::vector<uint8_t> rgba;            // row 0 = top
	std::vector<float>   depth;           // row 0 = top; window depth 0..1 (1 = nothing drawn)
	uint64_t uploads = 0;                 // tiles the backend copied into its atlas, cumulative
	uint64_t patches = 0;                 // drawn in this frame
	uint64_t drawCalls = 0;
	uint64_t rejected = 0;
	// --measure: what the backend spent on this frame. providerMs = the call that builds the frame (CPU), encodeMs = recording the draws (CPU),
	// gpuMs = the GPU's own time for the landscape pass (Metal), or on OpenGL the wall time of the draw up to glFinish (Apple GL has no timer
	// queries; it includes the CPU side, so it is an upper bound); -1 = not measured.
	double providerMs = 0.0, encodeMs = 0.0, gpuMs = -1.0;
	std::string error;
};

class Backend
{
public:
	virtual ~Backend() = default;
	virtual const char* name() const = 0;
	// Metal's scene pass rasterises with the plain GL view-projection (HE::kMetalClipFix is NOT applied), so its depth buffer holds the GL ndc z;
	// landscape patches have to follow, or they would not sort with the scene's objects and the sky.
	virtual bool depthIsNdc() const { return false; }
	// The backend's landscape class uploads and reads the baked far image (LandscapeRenderStatic::farMips). The others draw as without one.
	virtual bool takesFarImage() const { return false; }
	// The backend's landscape class looks at LandscapeRenderStatic::coarseRevision: it makes its coarse images again and leaves the tile
	// atlas alone (what IRenderer::Capabilities::landscapeCoarseRevision says of the real renderer). Then a brush stroke shows on the far
	// levels and a render window moves without a single tile being uploaded again.
	virtual bool refreshesCoarse() const { return false; }
	virtual bool init(std::string& error) = 0;
	virtual bool render(const RenderIn& in, RenderOut& out) = 0;
};

// Writes an RGBA8 PNG (main.cpp holds the one stb implementation).
void writePngFile(const std::string& path, int width, int height, const uint8_t* rgba);

std::unique_ptr<Backend> makeGlBackend();
#ifdef HE_CHECK_METAL
std::unique_ptr<Backend> makeMetalBackend();
#endif
#ifdef HE_CHECK_D3D11
std::unique_ptr<Backend> makeD3D11Backend();
#endif
#ifdef HE_CHECK_D3D12
std::unique_ptr<Backend> makeD3D12Backend();
#endif
#ifdef HE_CHECK_VULKAN
std::unique_ptr<Backend> makeVulkanBackend();
#endif
} // namespace gpucheck
