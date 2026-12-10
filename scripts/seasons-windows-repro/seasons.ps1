param([string[]]$Backends = @("D3D11","D3D12","Vulkan","OpenGL"))
# The four seasons per backend and group (native), Mountains also over RVT pages, plus the live switch Summer->Winter over pages.
$cam = "HE_DUMP_AUTOLAND=1|HE_DUMP_AUTOLANDPAINT=1|HE_DUMP_CAMX=-62|HE_DUMP_CAMY=316|HE_DUMP_CAMZ=0|HE_DUMP_PITCH=-20|HE_DUMP_YAW=90|HE_DUMP_TOD=0.55|HE_SKY_TIME=30|HE_DUMP_RENDERPATH=0|HE_DUMP_FRAMES=90|HE_DUMP_CLOUDMODE=0"
$rvt = "HE_RVT=1|HE_RVT_NATIVE_NEAR=0"
foreach ($b in $Backends) {
  foreach ($g in @("Mountains","Grassland","Forest")) {
    foreach ($s in 0..3) {
      & F:\hw330f\cap.ps1 -Name "sn_${b}_${g}_s$s" -Rhi $b -Set "$cam|HE_DUMP_AUTOLANDGROUP=$g|HE_DUMP_SEASON=$s"
    }
  }
  foreach ($s in 0..3) {
    & F:\hw330f\cap.ps1 -Name "sn_${b}_Mountains_s${s}_rvt" -Rhi $b -Set "$cam|$rvt|HE_DUMP_AUTOLANDGROUP=Mountains|HE_DUMP_SEASON=$s"
  }
  & F:\hw330f\cap.ps1 -Name "sn_${b}_Mountains_to3_rvt" -Rhi $b -Set "$cam|$rvt|HE_DUMP_AUTOLANDGROUP=Mountains|HE_DUMP_SEASON=1|HE_DUMP_SEASONTO=3"
}
"SEASONS DONE"
