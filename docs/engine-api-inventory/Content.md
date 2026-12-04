# Engine::Content — API inventory (Thema 360)

Module `Content` has one submodule, `Assets`: residency (load / unload / isLoaded) and asset kind for assets addressed by path or by handle. It never hands out pointers into the ContentManager (the slot map moves on registration); keep that rule. Header `<Engine/Content/Assets.h>`, Lua/Python `horizon.content.assets.*`.

Design (owner answer 97: scripts use real asset pins, not paths): `Asset<T>` is the typed handle (it carries the UUID); `Asset<>` is the untyped handle. Each function has a path (`String`) overload and an `Asset<>` overload. The old `*Id` spellings, the C ABI `AssetId` and the `Ctx&` parameter disappear. Only `load` reads from disk; the others never trigger a load. HorizonCode gets a real asset pin type: it holds the asset UUID and shows a dropdown of the project's assets filtered by the requested type (`Asset<StaticMesh>` lists meshes only, `Asset<>` lists all). The HC nodes below take the asset pin; the path (`String`) overloads stay for paths built at runtime. Lua/Python accept an asset reference as well as a path.

## Assets

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| content.load | load(asset: String) -> loaded: Bool (exec) | Engine::Content::Assets::load | load(path: String) -> Asset<> | Load Asset | rename (done, step 5b) | Param renamed asset -> path (it is a path). Returns only the handle (owner answer 98), invalid on failure (`isValid()`); no separate bool or `loaded` pin. Empty path or no ContentManager gives an invalid handle. Already loaded counts as success. |
| content.unload | unload(asset: String) -> unloaded: Bool (exec) | Engine::Content::Assets::unload | unload(path: String) -> bool | Unload Asset | rename (done, step 5b) | Path overload. Uses idForPath, so an unknown path returns false WITHOUT reading from disk. Anything still using the asset (mesh component, playing sound) loses it. |
| content.isLoaded | isLoaded(asset: String) -> loaded: Bool (pure) | Engine::Content::Assets::isLoaded | isLoaded(path: String) -> bool | Is Asset Loaded | rename (done, step 5b) | Path overload. Does not load. |
| content.typeName | typeName(asset: String) -> type: String (pure) | Engine::Content::Assets::type | type(path: String) -> AssetType | Asset Type | rename (done, step 5b) | Path overload; renamed typeName -> type because it returns an enum. Unknown path / null content / unloaded asset -> AssetType::Unknown (was empty string). |
| cpp:HE::api::content::loadId | loadId(Ctx&, path: const std::string&) -> HE::UUID (zero UUID on failure); no registry row | Engine::Content::Assets::load | (merged) | | merge into Engine::Content::Assets::load(path: String) -> Asset<> (done, step 5b) | The handle carries the UUID, so the id-returning spelling is the same function. |
| cpp:HE::api::content::unloadId | unloadId(Ctx&, id: const HE::UUID&) -> bool | Engine::Content::Assets::unload | (merged) | | merge into Engine::Content::Assets::unload(asset: Asset<>) -> bool (done, step 5b) | Handle overload. |
| cpp:HE::api::content::isLoadedId | isLoadedId(Ctx&, id: const HE::UUID&) -> bool | Engine::Content::Assets::isLoaded | (merged) | | merge into Engine::Content::Assets::isLoaded(asset: Asset<>) -> bool (done, step 5b) | Handle overload. |
| cpp:HE::api::content::typeNameId | typeNameId(Ctx&, id: const HE::UUID&) -> std::string | Engine::Content::Assets::type | (merged) | | merge into Engine::Content::Assets::type(asset: Asset<>) -> AssetType (done, step 5b) | String result becomes the enum. |
| cabi:HeContentServices.loadAsset | loadAsset(host, const char* relativePath, HeAssetId* out) -> bool (exec) | Engine::Content::Assets::load | (merged) | | merge into Engine::Content::Assets::load(path: String) -> Asset<> (done, item 13) | C ABI removed. Out-param + bool becomes an invalid handle on failure. |
| cabi:HeContentServices.unloadAsset | unloadAsset(host, HeAssetId id) -> bool (exec) | Engine::Content::Assets::unload | (merged) | | merge into Engine::Content::Assets::unload(asset: Asset<>) -> bool (done, item 13) | C ABI removed. |
| cabi:HeContentServices.isLoadedId | isLoadedId(host, HeAssetId id) -> bool (pure) | Engine::Content::Assets::isLoaded | (merged) | | merge into Engine::Content::Assets::isLoaded(asset: Asset<>) -> bool (done, item 13) | C ABI removed; Id suffix dropped. |
| cabi:HeContentServices.assetTypeName | assetTypeName(host, HeAssetId id, char* buf, int cap) -> int (pure, two-call) | Engine::Content::Assets::type | (merged) | | merge into Engine::Content::Assets::type(asset: Asset<>) -> AssetType (done, item 13) | C ABI removed; two-call string getter becomes an enum. |
| cabi:he::content::available | available() -> bool | Engine::Content::Assets | (none) | | remove (done, step 5b) | Availability check of the ABI table; Engine:: functions always exist (no content manager = neutral result). |
| cabi:he::content::load | load(path: const std::string&) -> AssetId (invalid on failure) | Engine::Content::Assets::load | template <class T> load(path: String) -> Asset<T> | | keep (done, step 5b) | Typed overload of the same function; residency only, no pointer access. Invalid handle on failure. |
| cabi:he::content::unload | unload(id: const AssetId&) -> bool | Engine::Content::Assets::unload | unload(asset: Asset<>) -> bool | | keep (done, step 5b) | Survivor for the handle overload (accepts any Asset<T>). false = was not loaded. |
| cabi:he::content::isLoaded | isLoaded(id: const AssetId&) -> bool | Engine::Content::Assets::isLoaded | isLoaded(asset: Asset<>) -> bool | | keep (done, step 5b) | Survivor for the handle overload. |
| cabi:he::content::typeName | typeName(id: const AssetId&) -> std::string | Engine::Content::Assets::type | type(asset: Asset<>) -> AssetType | | rename (done, step 5b) | Survivor for the handle overload; takes the untyped handle since T is unknown. Enum value names equal the old strings, except Scene -> Level. |

## New enums

- AssetType (existing `HE::AssetType` in `src/HE_Core/include/Types/Enums.h:85`, promoted to `Engine::Content::Assets::AssetType`; values are the old `assetTypeName` spellings, except `Scene` is renamed `Level` (R3: Level is the only name); a scene asset is an `Asset<Level>`): Unknown, StaticMesh, SkeletalMesh, Texture, Material, Level, Script, Audio, Font, Shader, Prefab, AnimationClip, PropertyAnimClip, MaterialFunction, Widget, HorizonCodeClass, InputAction, InputMappingContext, ParticleSystem, AnimatorStateMachine, StructType, EnumType, SaveGameTemplate, Theme, BoneMask, BlendSpace, Sequence, LandscapeFoliageLayer. Re-check against Enums.h when implementing (new kinds get added there).

## Handles (member functions)

- Asset (`Asset<T>` / `Asset<>`, first parameter of the handle overloads): `asset.unload()` ⇐ `Assets::unload(asset)`; `asset.isLoaded()` ⇐ `Assets::isLoaded(asset)`; `asset.type()` ⇐ `Assets::type(asset)`. `Assets::load(path)` stays a free function (it creates the handle). The free functions stay; methods are the second door in.

## Moved to other modules

None.

## Open questions for the owner

None. Former question 1 (`Asset<>` is defined in Content, other modules include `<Engine/Content/Asset.h>`) and 4 (AssetType values are enum members in Lua/Python, string conversion via the enum name) stand as recommended; 2 (asset pins) and 3 (`load` returns only the handle) were answered by the owner (97, 98).
