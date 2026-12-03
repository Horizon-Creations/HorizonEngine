#pragma once
// Engine::Content::Assets: which assets are resident (Content.md). Addressed by
// path or by an Asset<> handle; only load() reads from disk, and nothing here
// hands out a pointer into the content manager (its storage moves).
#include <Engine/EngineTypes.h>
#include <Engine/Content/Asset.h>

namespace Engine::Content::Assets {

// What an asset is. HE::AssetType's list in its order, with Level where the
// engine still says Scene (a level asset is an Asset<Level>).
HE_ENGINE_ENUM(AssetType, "Content.Assets",
               Unknown, StaticMesh, SkeletalMesh, Texture, Material, Level, Script, Audio,
               Font, Shader, Prefab, AnimationClip, PropertyAnimClip, MaterialFunction,
               Widget, HorizonCodeClass, InputAction, InputMappingContext, ParticleSystem,
               AnimatorStateMachine, StructType, EnumType, SaveGameTemplate, Theme, BoneMask,
               BlendSpace, Sequence, LandscapeFoliageLayer, CameraShake)

// Loads the asset (already resident counts). An invalid handle on failure, for an
// empty path or without a content manager.
AnyAsset load(const std::string& path);
template <AssetKind K> Asset<K> load(const std::string& path) { return Asset<K>(load(path).path()); }
// Lets go of it: whatever still uses it (a mesh, a playing sound) loses it. False
// for an asset that is not resident; an unknown path is not read from disk.
bool unload(const std::string& path);
bool isLoaded(const std::string& path);
// Unknown for an unknown path or an asset that is not resident.
AssetType type(const std::string& path);

template <AssetKind K> bool unload(const Asset<K>& asset)        { return unload(asset.path()); }
template <AssetKind K> bool isLoaded(const Asset<K>& asset)      { return isLoaded(asset.path()); }
template <AssetKind K> AssetType type(const Asset<K>& asset)     { return type(asset.path()); }

} // namespace Engine::Content::Assets

namespace Engine::Content {
template <AssetKind K> bool Asset<K>::unload() const               { return Assets::unload(m_path); }
template <AssetKind K> bool Asset<K>::isLoaded() const             { return Assets::isLoaded(m_path); }
template <AssetKind K> Assets::AssetType Asset<K>::type() const    { return Assets::type(m_path); }
} // namespace Engine::Content
