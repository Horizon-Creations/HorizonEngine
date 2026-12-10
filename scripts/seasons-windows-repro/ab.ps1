param([string[]]$Backends = @("D3D11","D3D12","Vulkan","OpenGL"), [string[]]$Groups = @("Mountains","Grassland","Forest"))
# Summer, shipped season material + new arrays (new) against the pre-ship material + old-layout arrays (old); new twice = noise floor.
$base = "HE_DUMP_AUTOLAND=1|HE_DUMP_SEASON=1|HE_DUMP_AUTOLANDPAINT=1|HE_DUMP_CAMX=-20|HE_DUMP_CAMY=315|HE_DUMP_CAMZ=0|HE_DUMP_PITCH=-20|HE_DUMP_YAW=-90|HE_DUMP_FRAMES=90"
foreach ($b in $Backends) {
  foreach ($g in $Groups) {
    $set = "$base|HE_DUMP_AUTOLANDGROUP=$g"
    & F:\hw330f\cap.ps1 -Name "ab_${b}_${g}_new"  -Rhi $b -Set $set
    & F:\hw330f\cap.ps1 -Name "ab_${b}_${g}_old"  -Rhi $b -Set $set -Deploy F:\hw330f\deploy\EditorOld
    & F:\hw330f\cap.ps1 -Name "ab_${b}_${g}_new2" -Rhi $b -Set $set
  }
}
"AB DONE"
