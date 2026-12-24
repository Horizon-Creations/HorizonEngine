#pragma once

// One texture on the card for everything that draws the same packaged one: each mesh with a
// material, the material's graph, a decal (Vulkan's twin: VulkanRenderer::SharedTexture).
// An exported game frees a texture's bytes after its upload, so a second upload had to read
// them from the package again, on the render thread, and put a second copy on the card.
// Only such textures belong in here: nothing but the package can change them.
//
// T = what the backend hands to its users: the view on D3D11, the resource on D3D12.
#include <Types/UUID.h>

#include <wrl/client.h>

#include <string>
#include <unordered_map>

namespace HE
{
template <class T>
class D3DSharedTextures
{
public:
    // The uses whose texture on the card differs: a 2D view or an array, sRGB or raw.
    static std::string key(const UUID& id, bool asArray, bool honourSrgb)
    {
        return std::to_string(id.hi) + ":" + std::to_string(id.lo) + (asArray ? "#arr" : "") + (honourSrgb ? "" : "#raw");
    }

    Microsoft::WRL::ComPtr<T> find(const std::string& k) const
    {
        const auto it = m_byKey.find(k);
        return it == m_byKey.end() ? Microsoft::WRL::ComPtr<T>() : it->second;
    }

    // Lets go of those that nobody else holds any more, too. Their users drop them only when no
    // frame in flight reads them, and an upload is rare, so this is the place to look.
    void add(const std::string& k, const Microsoft::WRL::ComPtr<T>& texture)
    {
        for (auto it = m_byKey.begin(); it != m_byKey.end();)
        {
            it->second->AddRef();
            it = it->second->Release() == 1 ? m_byKey.erase(it) : std::next(it);
        }
        m_byKey.emplace(k, texture);
    }

    size_t size() const { return m_byKey.size(); }

private:
    std::unordered_map<std::string, Microsoft::WRL::ComPtr<T>> m_byKey;
};
} // namespace HE
