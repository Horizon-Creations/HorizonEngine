# C ABI helpers (he::detail) — API inventory (Thema 360)

Module "-" holds the plumbing that has no home in the module tree: the helpers in `src/HE_Core/include/HorizonGameServices.h` lines 501-987 (the `he::detail` namespace of the old C ABI wrappers). The C ABI is removed under Thema 360 with no compatibility aliases, so nothing in this module gets a new path. Each row below is removed, and the notes say what replaces it.

## detail (C ABI helpers, `he::detail`)

| Old id | Current signature | New path | New signature | HC name | Action | Notes |
|---|---|---|---|---|---|---|
| cabi:he::detail::netSvc | `netSvc() -> const HeNetServices*` | - | - | - | remove | Table accessor of the removed C ABI. The same applies to svc, physSvc, inputSvc, contentSvc and antiCheatSvc (lines 496-500, outside the range) and to hcSvc. |
| cabi:he::detail::hcSvc | `hcSvc() -> const HeHcServices*` | - | - | - | remove | See netSvc. |
| cabi:he::detail::toC(AssetId) | `toC(const AssetId&) -> ::HeAssetId` | - | - | - | remove | C struct marshalling. `Asset<T>` handles replace `AssetId`. |
| cabi:he::detail::fromC(HeAssetId) | `fromC(const ::HeAssetId&) -> AssetId` | - | - | - | remove | See toC(AssetId). |
| cabi:he::detail::fromC(HeRaycastHit) | `fromC(const HeRaycastHit&) -> RaycastHit` | - | - | - | remove | The struct itself survives as `Engine::Physics::Query::RaycastHit` `{bool hit; Entity entity; Vec3 point (WORLD); Vec3 normal; float distance; int layer}`. The `HeRaycastHit` conversion goes away. Owned by the Physics module inventory, not re-listed here. |
| cabi:he::detail::fetchString | `template<Fn> fetchString(void* host, Fn fn) -> std::string` | - | - | - | remove | The two-call (buf, cap) string fetch is a C ABI artefact. The C++ API returns `String` directly. |
| cabi:he::detail::splitLines | `splitLines(const std::string&) -> std::vector<std::string>` | - | - | - | remove | It existed because the C table returns newline-joined lists. The new API returns `List<String>`. |

## New enums

None. The only candidate, `RaycastHit`, is a struct that belongs to `Engine::Physics::Query`.

## Moved to other modules

None. Every proposal here is a removal, with no new path in any module.

## Open questions for the owner

1. The He*Services structs, the `he::` wrapper namespaces (save, entity, physics, input, content, anticheat, net, hc) and `HE_IMPLEMENT_ENGINE_SERVICES` are removed with the same decision. Their per-function rows are inventoried in the owning modules, so this file lists only the `he::detail` helpers. Confirm that no row for the umbrella `HeEngineServices` and its ABI versions is wanted.
2. `HorizonGameServices.h` lines 1-500 contain the ABI structs and were not given as function proposals. Confirm that deleting the whole header is intended and not only the lines 501-987 section.
3. The wrappers null-check function pointers for tolerance of older engines and default to neutral values (for example `anticheat::check` returns true, `net::isAuthority` true, `net::localPlayer` 1, `input::mode` GameAndUI, `input::stickDeadzone` 0.15). Confirm that the new `Engine::` functions should keep these defaults when no host is bound. The neutral-defaults behaviour is outside this module and is recorded here so it is not lost.
