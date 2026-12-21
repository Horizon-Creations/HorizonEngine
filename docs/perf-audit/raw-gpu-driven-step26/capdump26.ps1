# Step 26 (topic 384): one headless HE_DUMP capture on D3D11 (private config dir, hidden window). Default scene = the shadow-instancing
# witness (a floor + seven default cubes with long shadows: the picture that reacts to every caster the shadow pass draws).
#
#   capdump26.ps1 -Label <name> [-Editor <exe>] [-Env "K=V","K=V"] [-Cam "TOD=0.35,PITCH=-18,CAMY=5"]
#
# Output: img\<label>.bmp, raw\<label>.log (the editor's log, copied). The D3D editor does not exit reliably after the dump (memory:
# vulkan-d3d-baseline-noise), so the script polls the log for "frame dumped" and then kills THAT process only.
param(
    [Parameter(Mandatory)][string]$Label,
    [string]$Editor = "F:\hw384t\new26\Editor\HorizonEditor.exe",
    [string[]]$Env = @(),
    [int]$Frames = 24
)
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$img = Join-Path $here "img"; $raw = Join-Path $here "raw"
New-Item -ItemType Directory -Force $img, $raw | Out-Null
$cfg = "F:\hw384t\scratch26\cfgdump"
New-Item -ItemType Directory -Force $cfg | Out-Null
'{ "RHI": 2 }' | Set-Content -Encoding ascii (Join-Path $cfg "config.json")

# Nothing from an earlier run may leak into this one (the env is process-wide).
Get-ChildItem Env: | Where-Object { $_.Name -like 'HE_*' } | ForEach-Object { Remove-Item "Env:$($_.Name)" }
$bmp = Join-Path $img "$Label.bmp"
Remove-Item $bmp -ErrorAction SilentlyContinue
$vars = @{
    HE_HIDDEN_WINDOW = "1"; HE_BACKGROUND_FPS = "0"; HE_CONFIG_DIR = $cfg; HE_SKY_TIME = "30"
    HE_DUMP_PATH = $bmp; HE_DUMP_QUIT = "1"; HE_DUMP_RHI = "D3D11"; HE_DUMP_FRAMES = "$Frames"
    HE_DUMP_SKYTEST = "1"; HE_DUMP_TOD = "0.35"; HE_DUMP_PITCH = "-18"; HE_DUMP_CAMX = "0"; HE_DUMP_CAMY = "5"; HE_DUMP_CAMZ = "0"
    HE_DUMP_SHADOWINSTTEST = "1"; HE_SHADOW_CACHE = "0"
}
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
"{0}: dumped={1} bmp={2} seconds={3} cullLines={4} cullMismatch={5} instLines={6} cameraGpu={7} errors={8}" -f $Label, $done, (Test-Path $bmp), [int]((Get-Date) - $t0).TotalSeconds,
    ([regex]::Matches($txt, 'GPU cull frame \d+')).Count, ([regex]::Matches($txt, 'GPU cull frame [^\r\n]*MISMATCH')).Count,
    ([regex]::Matches($txt, 'GPU Instances table frame')).Count, ([regex]::Matches($txt, 'the camera culls \d+ of \d+ static meshes on the GPU')).Count,
    ([regex]::Matches($txt, '\[ERROR\]')).Count
