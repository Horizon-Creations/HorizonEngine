param([string]$Name, [string]$Rhi = "D3D12", [string]$Set = "", [string]$Deploy = "F:\hw330f\deploy\Editor", [int]$Timeout = 300)
# One headless frame dump of the build under test. $Set: "K=V|K=V". Real APPDATA (engine content cache), scratch HE_CONFIG_DIR.
Get-ChildItem env: | Where-Object { $_.Name -like "HE_DUMP_*" -or $_.Name -like "HE_RVT*" -or $_.Name -like "HE_LANDSCAPE*" } | ForEach-Object { Remove-Item "env:$($_.Name)" }
$out = "F:\hw330f\shots"
New-Item -ItemType Directory -Force $out | Out-Null
$bmp = "$out\$Name.bmp"
if (Test-Path $bmp) { Remove-Item $bmp }
$cfg = "F:\hw330f\cfg\$Name"
if (Test-Path $cfg) { Remove-Item $cfg -Recurse -Force }
New-Item -ItemType Directory -Force $cfg | Out-Null
$env:HE_CONFIG_DIR = $cfg
$env:HE_COLLAB_OFFLINE = "1"; $env:HE_HIDDEN_WINDOW = "1"; $env:HE_BACKGROUND_FPS = "0"
$env:HE_DUMP_PATH = $bmp; $env:HE_DUMP_QUIT = "1"; $env:HE_DUMP_RHI = $Rhi
$env:HE_DUMP_FRAMES = "16"; $env:HE_DUMP_SKYTEST = "1"; $env:HE_DUMP_TOD = "0.4"; $env:HE_DUMP_COVERAGE = "0"
foreach ($kv in $Set.Split("|")) { if ($kv) { $i = $kv.IndexOf("="); Set-Item "env:$($kv.Substring(0,$i))" $kv.Substring($i + 1) } }
$log = "$Deploy\HorizonEngine.log"
if (Test-Path $log) { Remove-Item $log -ErrorAction SilentlyContinue }
$p = Start-Process -FilePath "$Deploy\HorizonEditor.exe" -WorkingDirectory $Deploy -PassThru
$deadline = (Get-Date).AddSeconds($Timeout)
$dumped = $null
while ((Get-Date) -lt $deadline -and -not $p.HasExited) {
    Start-Sleep -Milliseconds 500
    if ((Test-Path $log) -and (Select-String -Path $log -Pattern "frame dumped|frame dump failed" -Quiet)) {
        if (-not $dumped) { $dumped = Get-Date }
        elseif (((Get-Date) - $dumped).TotalSeconds -gt 5) { break }
    }
}
if (-not $p.HasExited) { $p.Kill(); $p.WaitForExit(10000) | Out-Null }
Copy-Item $log "$out\$Name.log" -ErrorAction SilentlyContinue
"== $Name ($Rhi) bmp=$(Test-Path $bmp)"
Select-String -Path "$out\$Name.log" -Pattern "EditorApplication: (HE_DUMP|witness|frame dump)|\[error\]|\[ERROR\]|ERROR|download|Cannot load|shader" |
    ForEach-Object { $_.Line -replace "^.*?EditorApplication: ", "" } | Select-Object -First 25
