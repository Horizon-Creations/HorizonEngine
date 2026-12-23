#pragma once
// Engine::Content::Asset<Kind>: a reference to one asset of the project, typed by
// what it is (Content.md). It holds the asset's content-relative path, the same
// thing a HorizonCode asset pin and a script pass; the kind is what lets the
// editor offer only assets of that kind and keeps a level from being passed
// where a sound is expected.
#include <string>
#include <type_traits>

namespace Engine::Content {

enum class AssetKind { Any, Level, Sound, Widget, Class, Texture, Material, Mesh, CameraShake, AnimationClip, Theme, Font };

namespace Assets { enum class AssetType : int; }

template <AssetKind K>
class Asset
{
public:
    static constexpr AssetKind kKind = K;
    Asset() = default;
    Asset(std::string path) : m_path(std::move(path)) {}
    Asset(const char* path) : m_path(path ? path : "") {}
    // Any typed reference is also an untyped one (Assets::unload(asset) …).
    template <AssetKind O, typename = std::enable_if_t<K == AssetKind::Any && O != AssetKind::Any>>
    Asset(const Asset<O>& other) : m_path(other.path()) {}
    // The content-relative path ("Levels/Arena.hescene").
    const std::string& path() const { return m_path; }
    // Whether it names an asset at all (an empty reference does not).
    bool isValid() const { return !m_path.empty(); }

    // Content::Assets on the handle (Engine/Content/Assets.h). Never loads.
    bool unload() const;
    bool isLoaded() const;
    Assets::AssetType type() const;

private:
    std::string m_path;
};

using AnyAsset   = Asset<AssetKind::Any>;
using LevelAsset = Asset<AssetKind::Level>;
using SoundAsset = Asset<AssetKind::Sound>;
// A HorizonCode class (what World::Entity::spawnClass places).
using ClassAsset = Asset<AssetKind::Class>;
// An authored shake (Content Browser: New > Rendering > Camera Shake), played by
// Rendering::Camera::playShake.
using CameraShakeAsset = Asset<AssetKind::CameraShake>;
// A UI theme (UI::Theme::set).
using ThemeAsset = Asset<AssetKind::Theme>;

} // namespace Engine::Content

#include <Engine/Content/Assets.h>
