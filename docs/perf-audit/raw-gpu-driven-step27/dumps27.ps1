# Step 27 (topic 384): the shadow-sensitive dump witnesses on OpenGL, every capture through capdump27.ps1 (HE_SHADOW_CACHE=0 inside).
#
#   dumps27.ps1        # sun scene (base / cpu / gpu x2, verify on), forward path, local point + spot light (cpu/gpu + their no-light controls),
#                      # no-shadow control, a forced pool grow (HE_GEO_POOL_KB=18)
#
# The base editor (new26) is the commit before this step: its GL path has no pool. HE_GPU_CULL=0 on the new editor must equal it pixel for
# pixel (the pool changed where the CPU draws read their meshes, nothing else); GPU vs CPU is the step's picture A/B.
# Camera of the local-light scenes: TOD=0 CAMY=207 CAMZ=2 PITCH=-38 (memory gpu-cull-witness-recipe-d3d12).
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$cap  = Join-Path $here "capdump27.ps1"
$BASE = "F:\hw384t\new26\Editor\HorizonEditor.exe"
$CPU  = @("HE_GPU_CULL=0")   # an array: "string" + "string" would glue the two into ONE garbled variable
$GPU  = @("HE_GPU_CULL=1")
$VER  = "HE_GPU_CULL_VERIFY=1", "HE_EXTRACT_VERIFY=1"
$LOC  = @("HE_DUMP_TOD=0", "HE_DUMP_CAMY=207", "HE_DUMP_CAMZ=2", "HE_DUMP_PITCH=-38")
foreach ($r in 1, 2) {
    & $cap -Label "dump-base-r$r" -Editor $BASE
    & $cap -Label "dump-cpu-r$r" -Env $CPU
    & $cap -Label "dump-gpu-r$r" -Env $GPU
}
& $cap -Label "dump-gpu-verify" -Env ($GPU + $VER)
& $cap -Label "dump-gpu-grow" -Env ($GPU + $VER + "HE_GEO_POOL_KB=18")
& $cap -Label "dump-cpu-grow" -Env ($CPU + "HE_GEO_POOL_KB=18")
& $cap -Label "dump-noshadow" -Env ($GPU + "HE_DUMP_SHADOW=0.5")
# the shadow views' count draw (default where the context has it) against the plain multi-draw (HE_GL_INDIRECT_COUNT=0)
& $cap -Label "dump-gpu-nocount" -Env ($GPU + $VER + "HE_GL_INDIRECT_COUNT=0")
& $cap -Label "fwd-base-r1" -Editor $BASE -Env @("HE_DUMP_RENDERPATH=0")
& $cap -Label "fwd-cpu-r1" -Env ($CPU + "HE_DUMP_RENDERPATH=0")
& $cap -Label "fwd-gpu-r1" -Env ($GPU + $VER + "HE_DUMP_RENDERPATH=0")
& $cap -Label "fwd-gpu-r2" -Env ($GPU + "HE_DUMP_RENDERPATH=0")   # no verify readbacks: the picture the user gets
& $cap -Label "fwd-noshadow" -Env ($GPU + "HE_DUMP_RENDERPATH=0" + "HE_DUMP_SHADOW=0.5")
foreach ($k in "point", "spot") {
    & $cap -Label "loc-$k-cpu-r1" -Env ($CPU + $LOC + "HE_DUMP_LOCALSHADOW=$k")
    & $cap -Label "loc-$k-gpu-r1" -Env ($GPU + $VER + $LOC + "HE_DUMP_LOCALSHADOW=$k")
    & $cap -Label "loc-$k-nocount" -Env ($GPU + $VER + $LOC + "HE_DUMP_LOCALSHADOW=$k" + "HE_GL_INDIRECT_COUNT=0")
    & $cap -Label "loc-$k-off"    -Env ($GPU + $LOC + "HE_DUMP_LOCALSHADOW=${k}off")
}
