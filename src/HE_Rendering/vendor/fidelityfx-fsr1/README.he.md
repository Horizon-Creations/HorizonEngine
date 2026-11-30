# AMD FidelityFX Super Resolution 1 (vendored)

- Source: https://github.com/GPUOpen-Effects/FidelityFX-FSR, commit `a21ffb8f6c13233ba336352bdff293894c706575`
  (`ffx-fsr/ffx_a.h`, `ffx-fsr/ffx_fsr1.h`, `license.txt`), fetched 2026-11-30 with the owner's OK (Hive topic 356).
- License: MIT (`license.txt`); the notice ships with the editor and the game export beside AMD's FSR SDK licence.
- Unmodified. SHA-256:
  - `ffx_a.h` f60e2722fcd13989523b9164d776ab382b3692791767f3bf8bb19967f763f3fb
  - `ffx_fsr1.h` 93c3922362ea7fc99cbcc698ca30c98de4f8c246d1fbb0b09e015ddef38ce3a5
  - `license.txt` db089274ce766da70f5b7d791029c3486f9f9e27c8c79c652689603d3192e802
- Used by `he_fsr1` (`include/HorizonRendering/Fsr1.h`): CPU constants (A_CPU) and the text embedded for the
  backends' runtime shader compilers; Vulkan's `fsr1_*` shaders include these files at build time.
