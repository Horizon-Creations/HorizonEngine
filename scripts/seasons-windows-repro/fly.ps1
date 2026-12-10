param([string]$Name, [string]$Rhi, [int]$Season, [string]$View = "oben", [int]$Warm = 60, [string]$Extra = "")
# One tile-world flight frame: the copied 40 km project, the Sky's season set in the scene, RVT on, the far image loaded.
Get-ChildItem env: | Where-Object { $_.Name -like "HE_DUMP_*" -or $_.Name -like "HE_RVT*" -or $_.Name -like "HE_LANDSCAPE*" } | ForEach-Object { Remove-Item "env:$($_.Name)" }
Set-Location F:\hw330f
py set_season.py $Season | Out-Null
$views = @{
  oben = '"pos": [38000, 3000, 38000], "lookAt": [12000, 0, 16000]'
  auge = '"pos": [20000, 70, 38000], "lookAt": [25000, 100, 0]'
}
$path = "F:\hw330f\flights\$View-$Warm.json"
@"
{ "fps": 30, "warmupSeconds": $Warm, "realtime": true,
  "keys": [ { "t": 0, $($views[$View]) }, { "t": 0.2, $($views[$View]) } ] }
"@ | Set-Content $path -Encoding ascii
$cfg = "F:\hw330f\cfg_fly_$Name"
Remove-Item $cfg -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory $cfg | Out-Null
$sets = @("--set","RuntimeVirtualTextures=true","--set","LandscapeFarBake=1","--set","RenderPath=0")
if ($env:NOSKYTIME -ne "1") { $env:HE_SKY_TIME = "30" }; $env:HE_NET_LOOPBACK_ONLY = "1"
if ($Extra) { foreach ($kv in $Extra.Split("|")) { $i = $kv.IndexOf("="); Set-Item "env:$($kv.Substring(0,$i))" $kv.Substring($i + 1) } }
$out = "F:\hw330f\flights\$Name.mp4"
$r = py C:\ProgramData\Hive\w\b-42a8ca-claude-seasons-330-finish\scripts\he_flythrough.py --project F:\hw330f\proj40\HEProject.heproj --path $path --out $out --cfgdir $cfg --rhi $Rhi @sets --editor F:\hw330f\deploy\Editor\HorizonEditor.exe --keep-frames --timeout 900 2>&1
$frames = Get-ChildItem "F:\hw330f\flights\${Name}_frames\frame_*.ppm" | Sort-Object Name
if ($frames) { Copy-Item $frames[-1].FullName "F:\hw330f\flights\$Name.ppm" -Force }
Remove-Item "F:\hw330f\flights\${Name}_frames" -Recurse -Force -ErrorAction SilentlyContinue
"== $Name $Rhi season $Season $View : $($frames.Count) frames; errors in log: $((Select-String -Path "F:\hw330f\flights\$Name.log" -Pattern '\[ERROR\]' -ErrorAction SilentlyContinue | Measure-Object).Count)"
$r | Where-Object { $_ -match "tiles on the CPU|virtual texture" } | ForEach-Object { $_.ToString().Substring(0, [Math]::Min(200, $_.ToString().Length)) }

