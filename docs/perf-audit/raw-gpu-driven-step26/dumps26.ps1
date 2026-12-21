# Step 26 (topic 384): the shadow-sensitive dump witnesses on D3D11, every capture through capdump26.ps1 (HE_SHADOW_CACHE=0 inside).
#
#   dumps26.ps1        # sun scene (cpu/gpu x2, verify on), forward path, local point + spot light (cpu/gpu + their no-light controls), no-shadow control
#
# Camera of the local-light scenes: TOD=0 CAMY=207 CAMZ=2 PITCH=-38 (memory gpu-cull-witness-recipe-d3d12). The GPU captures have the
# verify counters on (their INFO lines show up in the log counts printed per capture); the CPU ones are HE_GPU_CULL=0.
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$cap  = Join-Path $here "capdump26.ps1"
$CPU  = @("HE_GPU_CULL=0")   # an array: "string" + "string" would glue the two into ONE garbled variable
$GPU  = "HE_GPU_CULL=1", "HE_GPU_CULL_VERIFY=1", "HE_EXTRACT_VERIFY=1"
$LOC  = "HE_DUMP_TOD=0", "HE_DUMP_CAMY=207", "HE_DUMP_CAMZ=2", "HE_DUMP_PITCH=-38"
foreach ($r in 1, 2) {
    & $cap -Label "dump-cpu-r$r" -Env $CPU
    & $cap -Label "dump-gpu-r$r" -Env $GPU
}
& $cap -Label "dump-noshadow" -Env ($GPU + "HE_DUMP_SHADOW=0.5")
& $cap -Label "fwd-cpu-r1" -Env ($CPU + "HE_DUMP_RENDERPATH=0")
& $cap -Label "fwd-gpu-r1" -Env ($GPU + "HE_DUMP_RENDERPATH=0")
& $cap -Label "fwd-noshadow" -Env ($GPU + "HE_DUMP_RENDERPATH=0" + "HE_DUMP_SHADOW=0.5")
foreach ($k in "point", "spot") {
    & $cap -Label "loc-$k-cpu-r1" -Env ($CPU + $LOC + "HE_DUMP_LOCALSHADOW=$k")
    & $cap -Label "loc-$k-gpu-r1" -Env ($GPU + $LOC + "HE_DUMP_LOCALSHADOW=$k")
    & $cap -Label "loc-$k-off"    -Env ($GPU + $LOC + "HE_DUMP_LOCALSHADOW=${k}off")
}
