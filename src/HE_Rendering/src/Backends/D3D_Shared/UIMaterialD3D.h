#pragma once
// ─────────────────────────────────────────────────────────────────────────────
// A node-graph material on a UI quad (UIRenderObject::materialAssetId, Thema 342):
// the half D3D11Renderer and D3D12Renderer do alike. Same split as GL's
// GetOrBuildUIMaterialProgram and Vulkan's GetOrBuildUIMaterialPipeline: the
// shader pair (the pak's baked one first, else uiVertex + fragment), the
// repurposed U block of MaterialShaderLibrary::uiVertex, HeUI and the UI pass's
// own HeLighting. Caching, binding and state restore are per API.
//
// D3D's clip space has y up like GL's, so the rectangle is handed over as GL
// hands it over; Vulkan's mirrored rectangle is not needed here.
// ─────────────────────────────────────────────────────────────────────────────
#include "Backends/D3D_Shared/D3DStartupTiming.h" // timedD3DCompile
#include <ContentManager/ContentManager.h>
#include <Diagnostics/Log.h>
#include <HorizonRendering/RenderWorld.h>
#include <Renderer/UIRenderObject.h>
#include <material/MaterialShaderLibrary.h>
#include <SDL3/SDL_timer.h>
#include <wrl/client.h>
#include <cstdlib>
#include <string>

namespace HE::d3dui
{
// uiVertex's U block, laid out like the mesh path's (std140, b1 in the vertex shader).
struct UBlock { glm::mat4 mvp, model; glm::vec4 color, flags, pbr; };
static_assert(sizeof(UBlock) == 176, "material U block must be std140 176 B");

// HeUI (MaterialGraph's preamble, b8 in the pixel shader): the element under the pixel.
struct HeUIBlock { glm::vec4 rect, radius, state, screen; };

inline UBlock quadU(const UIRenderObject& obj, int width, int height)
{
    UBlock u{};
    u.model[0] = glm::vec4(obj.position.x, obj.position.y, obj.size.x, obj.size.y); // rect px
    u.model[1] = glm::vec4(0.0f, 0.0f, 1.0f, 1.0f);                                // uvRect
    u.model[2] = glm::vec4(static_cast<float>(width), static_cast<float>(height), 0.0f, 0.0f);
    u.model[3] = glm::vec4(obj.rotation, obj.rotationPivot.x, obj.rotationPivot.y, 0.0f);
    u.color    = obj.color;
    return u;
}

inline HeUIBlock quadHeUI(const UIRenderObject& obj, int width, int height)
{
    // screen.z = 0: a backdrop texture here has its first row at the top.
    return { { obj.size.x, obj.size.y, obj.position.x, obj.position.y },
             obj.cornerRadius,
             obj.uiState,
             { static_cast<float>(width), static_cast<float>(height), 0.0f, 0.0f } };
}

// The UI pass's own HeLighting: DrawScene fills none in a scene without objects, and the
// graph's Time input (sunDir.w) has to run on a menu with nothing behind it.
inline MaterialShaderLibrary::Lighting frameLighting(const RenderWorld& rw)
{
    MaterialShaderLibrary::Lighting lit{};
    glm::vec3 sunDir, sunColor;
    rw.dominantDirectionalLight(sunDir, sunColor);
    static const char* s_timeOv = std::getenv("HE_SKY_TIME"); // pinned for captures, as in DrawScene
    lit.sunDir[0] = sunDir.x; lit.sunDir[1] = sunDir.y; lit.sunDir[2] = sunDir.z;
    lit.sunDir[3] = (s_timeOv && *s_timeOv) ? static_cast<float>(std::atof(s_timeOv))
                                            : static_cast<float>(SDL_GetTicks()) / 1000.0f;
    lit.sunColor[0] = sunColor.r; lit.sunColor[1] = sunColor.g; lit.sunColor[2] = sunColor.b;
    lit.ambient[0] = rw.ambient.r; lit.ambient[1] = rw.ambient.g; lit.ambient[2] = rw.ambient.b;
    lit.camPos[0] = rw.camera.position.x; lit.camPos[1] = rw.camera.position.y; lit.camPos[2] = rw.camera.position.z;
    return lit;
}

// VS + PS bytecode of a material's UI draw. `precompiled` is the asset's variant for this
// backend (MaterialShaderLibrary::precompiledFor, may be null); a baked pair FXC rejects
// falls through to the cross-compile, as on the mesh path. False (logged): draw plain.
inline bool compile(MaterialShaderLibrary& lib, const MaterialShaderVariant* precompiled,
                    uint64_t hash, const std::string& frag, const char* tag,
                    Microsoft::WRL::ComPtr<ID3DBlob>& vs, Microsoft::WRL::ComPtr<ID3DBlob>& ps)
{
    UINT flags = 0;
#ifdef _DEBUG
    flags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#endif
    auto pair = [&](const std::string& vsSrc, const std::string& psSrc) -> bool
    {
        vs.Reset(); ps.Reset();
        Microsoft::WRL::ComPtr<ID3DBlob> vsErr, psErr;
        if (SUCCEEDED(d3dtiming::timedD3DCompile(vsSrc.c_str(), vsSrc.size(), "uiMatVS", nullptr, nullptr,
                                                 "main", "vs_5_0", flags, 0, &vs, &vsErr))
            && SUCCEEDED(d3dtiming::timedD3DCompile(psSrc.c_str(), psSrc.size(), "uiMatPS", nullptr, nullptr,
                                                    "main", "ps_5_0", flags, 0, &ps, &psErr)))
            return true;
        const ID3DBlob* err = psErr ? psErr.Get() : vsErr.Get();
        HE_LOG_WARN(RHI, "%s", (std::string(tag) + ": UI material compile failed: "
            + (err ? static_cast<const char*>(const_cast<ID3DBlob*>(err)->GetBufferPointer()) : "")).c_str());
        return false;
    };
    if (precompiled && !precompiled->uiVertex.empty() && !precompiled->fragment.empty()
        && pair(precompiled->uiVertex, precompiled->fragment))
        return true;
    const MaterialShaderLibrary::Compiled& v = lib.uiVertex(MaterialShaderLibrary::Backend::HLSL);
    const MaterialShaderLibrary::Compiled& f = lib.fragment(hash, frag, MaterialShaderLibrary::Backend::HLSL);
    if (!v.ok || !f.ok)
    {
        HE_LOG_WARN(RHI, "%s", (std::string(tag) + ": UI material cross-compile failed, the quad draws plain: "
                                + v.log + " " + f.log).c_str());
        return false;
    }
    return pair(v.source, f.source);
}
} // namespace HE::d3dui
