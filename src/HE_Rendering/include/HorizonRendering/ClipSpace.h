#pragma once
#include <string>
#include <Math/Math.h>

// ─── Clip-space remaps ────────────────────────────────────────────────────────
// The shared RenderExtractor builds every camera / light projection with OpenGL
// conventions (Y up, depth -1..1). Backends whose NDC differs pre-multiply one of
// these fix-ups instead of depending on how glm happened to be compiled for them
// (GLM_FORCE_DEPTH_ZERO_TO_ONE is set on some targets and not others, so the
// matrices must be explicit).
//
// Header-only constants: the backend static libraries reuse HorizonRendering's
// include path but do not link the shared library, and exported *data* has no
// import thunk on MSVC — so these must be inline, not HE_RENDERING_API.
namespace HE
{

// Depth only: -1..1 → 0..1. NDC y stays up. Used by D3D11, D3D12 and Metal —
// their three local copies were byte-identical. D3D and Metal both flip V when
// SAMPLING instead (texture origin is top-left), which is why no y flip belongs
// in the matrix.
inline const glm::mat4 kZeroToOneDepthClipFix(
	1.0f, 0.0f, 0.0f, 0.0f,
	0.0f, 1.0f, 0.0f, 0.0f,
	0.0f, 0.0f, 0.5f, 0.0f,
	0.0f, 0.0f, 0.5f, 1.0f);

// Backend-facing spellings of the same matrix — kept so call sites still read as
// "this is the D3D fix" / "this is the Metal fix".
inline const glm::mat4& kD3DClipFix   = kZeroToOneDepthClipFix;
inline const glm::mat4& kMetalClipFix = kZeroToOneDepthClipFix;

// Vulkan additionally flips Y in clip space (its NDC y points down).
inline const glm::mat4 kVulkanClipFix(
	1.0f, 0.0f, 0.0f, 0.0f,
	0.0f,-1.0f, 0.0f, 0.0f,
	0.0f, 0.0f, 0.5f, 0.0f,
	0.0f, 0.0f, 0.5f, 1.0f);

// A projection whose depth convention is not known at the call site, brought to
// the GL one (-1..1) every fix above expects as its input. The D3D and Vulkan
// backends compile with GLM_FORCE_DEPTH_ZERO_TO_ONE and the shared extractor
// and the editor do not, so the SAME inline projection helper (glm::perspective
// underneath) yields 0..1 in one translation unit and -1..1 in the next — and
// once both are linked into one binary it is not even certain which body the
// linker kept. Rather than guess, read it off the matrix: project a point on
// the near plane (`nearViewZ` = -nearPlane for a perspective camera, the view-
// space z of the near plane for an orthographic one) and look where it lands.
// -1 → GL already; 0 → zero-to-one, undone here.
inline glm::mat4 toNegOneToOneDepth(const glm::mat4& proj, float nearViewZ)
{
	const glm::vec4 c = proj * glm::vec4(0.0f, 0.0f, nearViewZ, 1.0f);
	const float ndcZ  = c.w != 0.0f ? c.z / c.w : c.z;
	if (ndcZ < -0.5f) return proj;
	// Inverse of kZeroToOneDepthClipFix: z' = 2z - w.
	const glm::mat4 undo(
		1.0f, 0.0f, 0.0f, 0.0f,
		0.0f, 1.0f, 0.0f, 0.0f,
		0.0f, 0.0f, 2.0f, 0.0f,
		0.0f, 0.0f,-1.0f, 1.0f);
	return undo * proj;
}

// Reversed-Z: a GL projection (depth -1..1) rebuilt so the near plane lands on
// depth 1 and the far plane on 0 (zero-to-one, y unchanged). With a float depth
// buffer the float's own spacing then follows 1/z and distant surfaces keep
// their separation. Built from near/far in double, not as a matrix product: a
// product (z' = (w - z) / 2) computes 1 + P[2][2] ≈ 1 - 1.00002 in float and
// throws away the very bits the convention is for.
inline glm::mat4 reversedZProjection(const glm::mat4& glProj)
{
	glm::mat4 r = glProj;
	const double a = glProj[2][2], b = glProj[3][2];
	if (glProj[2][3] != 0.0f)   // perspective: z_gl = (a·z + b) / -z
	{
		// GL: a = -(f+n)/(f-n), b = -2fn/(f-n), so n = b/(a-1) and f/n = (a-1)/(a+1).
		// Reversed: depth = n/(f-n) + fn/(f-n)/-z. An infinite far (a = -1) leaves n/-z.
		const double n = b / (a - 1.0);
		if (a + 1.0 == 0.0) { r[2][2] = 0.0f; r[3][2] = static_cast<float>(n); }
		else
		{
			const double f = n * (a - 1.0) / (a + 1.0);
			r[2][2] = static_cast<float>(n / (f - n));
			r[3][2] = static_cast<float>(f * n / (f - n));
		}
		r[0][2] = 0.0f;
		r[1][2] = 0.0f;
	}
	else                        // orthographic: z_gl is linear, so the product is exact enough
	{
		r[0][2] = -0.5f * glProj[0][2];
		r[1][2] = -0.5f * glProj[1][2];
		r[2][2] = static_cast<float>(-0.5 * a);
		r[3][2] = static_cast<float>(0.5 - 0.5 * b);
	}
	return r;
}

// A GLSL source with HE_REVERSED_Z defined right after its #version: the shared shaders that test the
// scene depth for "far" (HE_IS_FAR and friends) switch on it, for the backends whose camera depth is reversed.
inline std::string withReversedZDefine(std::string src)
{
	const size_t eol = src.find('\n');
	src.insert(eol == std::string::npos ? 0 : eol + 1, "#define HE_REVERSED_Z 1\n");
	return src;
}

// Vulkan's reversed-Z camera matrix: reversedZProjection with NDC y pointing down
// (kVulkanClipFix's flip without its depth remap).
inline glm::mat4 vulkanReversedZProjection(const glm::mat4& glProj)
{
	glm::mat4 r = reversedZProjection(glProj);
	for (int c = 0; c < 4; ++c) r[c][1] = -r[c][1];
	return r;
}

} // namespace HE
