#pragma once
// Engine::Content::Asset<Kind>: a reference to one asset of the project, typed by
// what it is (Content.md). It holds the asset's content-relative path, the same
// thing a HorizonCode asset pin and a script pass; the kind is what lets the
// editor offer only assets of that kind and keeps a level from being passed
// where a sound is expected.
#include <string>

namespace Engine::Content {

enum class AssetKind { Any, Level, Sound, Widget, Class, Texture, Material, Mesh, CameraShake };

template <AssetKind K>
class Asset
{
public:
    static constexpr AssetKind kKind = K;
    Asset() = default;
    Asset(std::string path) : m_path(std::move(path)) {}
    Asset(const char* path) : m_path(path ? path : "") {}
    // The content-relative path ("Levels/Arena.hescene").
    const std::string& path() const { return m_path; }
    // Whether it names an asset at all (an empty reference does not).
    bool isValid() const { return !m_path.empty(); }

private:
    std::string m_path;
};

using LevelAsset = Asset<AssetKind::Level>;
using SoundAsset = Asset<AssetKind::Sound>;
// An authored shake (Content Browser: New > Rendering > Camera Shake), played by
// Rendering::Camera::playShake.
using CameraShakeAsset = Asset<AssetKind::CameraShake>;

} // namespace Engine::Content
