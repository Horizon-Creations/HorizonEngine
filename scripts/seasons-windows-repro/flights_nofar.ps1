param([string[]]$Backends = @("D3D11","D3D12","Vulkan","OpenGL"))
foreach ($b in $Backends) {
  foreach ($v in @(@("oben", 40), @("auge", 60))) {
    foreach ($s in 0..3) {
      & F:\hw330f\fly.ps1 -Name "nf_${b}_$($v[0])_s$s" -Rhi $b -Season $s -View $v[0] -Warm $v[1] -Extra "HE_LS_FAR=0"
    }
  }
}
"NOFAR DONE"
