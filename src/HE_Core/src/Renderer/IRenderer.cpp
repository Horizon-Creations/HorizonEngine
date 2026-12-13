#include "Renderer/IRenderer.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>

namespace
{
// A global and not a member: the lighting fill (HE_Rendering, FillMaterialWind) has no
// renderer to ask, and the quality setting is per process anyway. Defined here, in
// HE_Core, so every module reads the same one (a header-inline static would be one
// copy per DLL).
std::atomic<int> s_materialQuality{ 2 };
}

void IRenderer::SetQualitySettings(const QualitySettings& s)
{
    m_quality = s;
    s_materialQuality.store(std::clamp(s.materialQuality, 0, 2), std::memory_order_relaxed);
}

namespace
{
// -1 unset, else the variable's 0/1.
int envSwitch(const char* name) { const char* e = std::getenv(name); return e && *e ? (*e == '1' ? 1 : 0) : -1; }
}

bool IRenderer::GpuCullWanted() const
{
    static const int env = envSwitch("HE_GPU_CULL");
    return env >= 0 ? env == 1 : m_quality.gpuDriven;
}

bool IRenderer::ClusterLodWanted() const
{
    static const int env = envSwitch("HE_CLUSTER_LOD");
    return GpuCullWanted() && (env >= 0 ? env == 1 : m_quality.gpuDriven);
}

float IRenderer::ClusterErrorPx() const
{
    static const float env = [] { const char* e = std::getenv("HE_CLUSTER_ERROR_PX"); return e && *e ? float(std::atof(e)) : 0.0f; }();
    return env > 0.0f ? env : std::clamp(m_quality.geometryDetailPx, 0.25f, 16.0f);
}

int IRenderer::MaterialQualityLevel() { return s_materialQuality.load(std::memory_order_relaxed); }

void* IRenderer::CreateImGuiTexture(const void*, int, int) { return nullptr; }
void  IRenderer::DestroyImGuiTexture(void*)               {}
