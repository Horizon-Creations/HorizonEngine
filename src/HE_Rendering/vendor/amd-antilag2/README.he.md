# AMD Anti-Lag 2 SDK (vendored)

- Source: https://github.com/GPUOpen-LibrariesAndSDKs/AntiLag2-SDK, commit `390aa4a8c8655d0ae6e90079db2c85e103a96da3`
  (`ffx_antilag2_dx11.h`, `ffx_antilag2_dx12.h`, `LICENSE.txt`, `README.md`), fetched 2026-11-30 with the owner's OK
  (Hive topic 356, step 14). The samples are not taken.
- License: MIT (`LICENSE.txt`). Header-only: at runtime it asks the AMD driver (`amdxc64.dll` / the D3D11 driver
  extension) for its interface; on any other GPU Initialize fails and nothing else happens.
- Vulkan has no SDK file: it is the device extension `VK_AMD_anti_lag`.
- Unmodified. SHA-256:
  - `ffx_antilag2_dx11.h` 1248c71ed73b38827e30a89f59a6698a147b7f8bc9c01dcfbc8095ea6e89ab30
  - `ffx_antilag2_dx12.h` 0554c804cfb02442974b90cf1887031bfd18d41fba2054a2cd23c8ee65e6265f
  - `LICENSE.txt` 020463d3b92d6d901c9b9d93a432359529be76883bb48f76eaeeecaea2f15c71
