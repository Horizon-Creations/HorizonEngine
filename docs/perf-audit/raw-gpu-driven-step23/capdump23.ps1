# Step 23 (topic 384): one headless HE_DUMP capture of the shadow-instancing witness scene (a floor + seven default cubes with long
# shadows: the picture that reacts to every caster the shadow pass draws), D3D12, private config dir, hidden window.
#
#   capdump23.ps1 -Label <name> [-Editor <exe>] [-Env "K=V","K=V"] [-Debug] [-Cam "TOD=0.35,PITCH=-18,CAMY=5"]
#
# Output: img\<label>.bmp, raw\<label>.log (the editor's log, copied). The D3D12 editor does not exit after the dump (memory:
# vulkan-d3d-baseline-noise), so the script polls the log for "frame dumped" and then kills THAT process only.
param(
    [Parameter(Mandatory)][string]$Label,
    [string]$Editor = "F:\hw384t\new23\Editor\HorizonEditor.exe",
    [string[]]$Env = @(),
    [switch]$DebugLayer,
    [int]$Frames = 24
)
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$img = Join-Path $here "img"; $raw = Join-Path $here "raw"
New-Item -ItemType Directory -Force $img, $raw | Out-Null
$cfg = "F:\hw384t\scratch23\cfgdump"
New-Item -ItemType Directory -Force $cfg | Out-Null
'{ "RHI": 3 }' | Set-Content -Encoding ascii (Join-Path $cfg "config.json")

# Nothing from an earlier run may leak into this one (the env is process-wide).
Get-ChildItem Env: | Where-Object { $_.Name -like 'HE_*' } | ForEach-Object { Remove-Item "Env:$($_.Name)" }
$bmp = Join-Path $img "$Label.bmp"
Remove-Item $bmp -ErrorAction SilentlyContinue
$vars = @{
    HE_HIDDEN_WINDOW = "1"; HE_BACKGROUND_FPS = "0"; HE_CONFIG_DIR = $cfg; HE_SKY_TIME = "30"
    HE_DUMP_PATH = $bmp; HE_DUMP_QUIT = "1"; HE_DUMP_RHI = "D3D12"; HE_DUMP_FRAMES = "$Frames"
    HE_DUMP_SKYTEST = "1"; HE_DUMP_TOD = "0.35"; HE_DUMP_PITCH = "-18"; HE_DUMP_CAMX = "0"; HE_DUMP_CAMY = "5"; HE_DUMP_CAMZ = "0"
    HE_DUMP_SHADOWINSTTEST = "1"; HE_SHADOW_CACHE = "0"
}
if ($DebugLayer) { $vars.HE_GPU_DEBUG = "1" }
foreach ($kv in $Env) { $k, $v = $kv -split '=', 2; $vars[$k] = $v }
foreach ($k in $vars.Keys) { Set-Item "Env:$k" $vars[$k] }

$dir = Split-Path -Parent $Editor
$log = Join-Path $dir "HorizonEngine.log"
Remove-Item $log -ErrorAction SilentlyContinue   # a poll on the old log would close the new editor (memory: editor-log-stdout-buffered)
$p = Start-Process -FilePath $Editor -WorkingDirectory $dir -PassThru
$t0 = Get-Date; $done = $false
while (((Get-Date) - $t0).TotalSeconds -lt 180 -and -not $p.HasExited) {
    Start-Sleep -Milliseconds 500
    if ((Test-Path $log) -and (Select-String -Path $log -Pattern "frame dumped" -Quiet)) { $done = $true; Start-Sleep -Seconds 2; break }
}
if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force }
Start-Sleep -Milliseconds 500
if (Test-Path $log) { Copy-Item $log (Join-Path $raw "$Label.log") -Force }
Get-ChildItem Env: | Where-Object { $_.Name -like 'HE_*' } | ForEach-Object { Remove-Item "Env:$($_.Name)" }
$txt = if (Test-Path (Join-Path $raw "$Label.log")) { Get-Content (Join-Path $raw "$Label.log") -Raw } else { "" }
"{0}: dumped={1} bmp={2} seconds={3} cullLines={4} cullMismatch={5} instLines={6} dbgWarn={7} dbgErr={8}" -f $Label, $done, (Test-Path $bmp), [int]((Get-Date) - $t0).TotalSeconds,
    ([regex]::Matches($txt, 'GPU cull frame \d+')).Count, ([regex]::Matches($txt, 'GPU cull frame [^\r\n]*MISMATCH')).Count,
    ([regex]::Matches($txt, 'GPU Instances table frame')).Count, ([regex]::Matches($txt, '\[ WARN\][^\r\n]*D3D12 debug layer:')).Count,
    ([regex]::Matches($txt, '\[ERROR\][^\r\n]*D3D12 debug layer:')).Count
