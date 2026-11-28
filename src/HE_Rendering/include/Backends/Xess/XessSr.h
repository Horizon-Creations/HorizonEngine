#pragma once
// Intel XeSS Super Resolution (docs/upscalers-fsr-dlss-xess-plan-2026-11-27.md, step 18). libxess.dll (cmake/HeXess.cmake)
// is loaded at run time beside the engine module and called through GetProcAddress, so nothing links against it. One
// context per process, like the renderer that owns it: D3D12 after the device, Vulkan after the device (its instance and
// device asked XeSS's extensions and features first). On Intel Arc it runs Intel's XMX path, elsewhere the cross-vendor
// DP4a one (SM 6.4); a GPU or build without it leaves available() false and IRenderer::ResolveAAMethod falls back
// (XeSS -> FSR -> TAA). HE_XESS=0 keeps it off.
#include <glm/glm.hpp>
#include <cstdint>
#include <string>
#include <vector>

namespace HE
{
class XessSr
{
public:
    enum class Api { D3D12, Vulkan };
    static XessSr& instance();

    // D3D12: the device (ID3D12Device*) — loads libxess.dll and makes the context; decides available().
    bool initD3D12(void* device);
    // Vulkan, before the instance: the instance extensions XeSS needs (and the API version it wants). Loads the DLL.
    bool vkInstanceExtensions(std::vector<const char*>& out, uint32_t& minApiVersion);
    // Vulkan, before the device: its device extensions, and its features patched into `featureChain` (a writable pNext
    // chain headed by VkPhysicalDeviceFeatures2; the structures XeSS adds stay its own).
    bool vkDeviceExtensions(void* instance, void* physicalDevice, std::vector<const char*>& out);
    bool vkPatchDeviceFeatures(void* instance, void* physicalDevice, void** featureChain);
    // Vulkan, after the device: the context; decides available().
    bool initVulkan(void* instance, void* physicalDevice, void* device);
    void shutdown();

    bool available() const { return m_ctx != nullptr; }
    const std::string& version() const { return m_version; }

    // The context is initialised for one output size and quality (Intel: re-initialising waits for nothing — the caller
    // makes sure no frame in flight still executes into it, then calls ensure()). The quality follows the render scale:
    // 1 Native AA, 0.67 Quality, 0.59 Balanced, 0.5 Performance, 0.33 Ultra Performance.
    bool sizedFor(uint32_t displayW, uint32_t displayH, float scale) const;
    bool initialised() const { return m_initW != 0; }
    bool ensure(uint32_t displayW, uint32_t displayH, float scale);

    // XeSS's jitter in input pixels, [-0.5, 0.5]: Halton(2,3) over at least 8 x (display / render)^2 phases (Intel's
    // minimum sequence length for the ratio).
    static glm::vec2 jitter(uint32_t index, uint32_t renderW, uint32_t displayW);

    // One image. D3D12: native = ID3D12Resource* (inputs in NON_PIXEL_SHADER_RESOURCE, output in UNORDERED_ACCESS).
    // Vulkan: native = VkImage, view = VkImageView, format = VkFormat (inputs SHADER_READ_ONLY_OPTIMAL, output GENERAL).
    struct Image
    {
        void*    native = nullptr;
        void*    view = nullptr;
        uint32_t format = 0;
        uint32_t width = 0, height = 0;
    };
    struct Eval
    {
        void*     cmd = nullptr;            // ID3D12GraphicsCommandList* / VkCommandBuffer (outside a render pass)
        Image     color, depth, motion, output;
        uint32_t  renderW = 0, renderH = 0;
        glm::vec2 jitter{ 0.0f };           // input pixels, as XeSS wants it (the renderer owns the sign)
        glm::vec2 mvecScale{ 1.0f };        // the velocity image -> XeSS's pixels to the previous frame
        bool      reset = false;
    };
    // XeSS's own descriptor heap / pipelines are left on the command list: the caller binds its own again.
    bool evaluate(const Eval& e);

private:
    XessSr() = default;
    bool load();
    void logVersion();
    void*       m_module = nullptr;
    void*       m_fns = nullptr;      // the resolved function table (XessSr.cpp)
    void*       m_ctx = nullptr;      // xess_context_handle_t
    Api         m_api = Api::D3D12;
    bool        m_tried = false;
    uint32_t    m_initW = 0, m_initH = 0;
    int         m_quality = 0;        // xess_quality_settings_t of the last init
    std::string m_version;
};
} // namespace HE
