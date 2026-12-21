# Step 25 (topic 384): one headless HE_DUMP capture of a foliage witness (HE_DUMP_FOLIAGETEST), D3D12, private config dir, hidden window.
#
#   capdump25.ps1 -Label <name> [-Editor <exe>] [-Env "K=V","K=V"] [-DebugLayer] [-Frames 40]
#
# Output: img\<label>.bmp, raw\<label>.log (the editor's log, copied). The D3D12 editor does not exit after the dump (memory:
# vulkan-d3d-baseline-noise), so the script polls the log for "frame dumped" and then kills THAT process only.
# The A/B pairs differ by HE_FOLIAGE_GPU=0 (the clusters) only; HE_DUMP_* keys without the prefix go through -Env as written.
param(
    [Parameter(Mandatory)][string]$Label,
    [string]$Editor = "F:\hw384t\deploy\Editor\HorizonEditor.exe",
    [string[]]$Env = @(),
    [switch]$DebugLayer,
    [int]$Frames = 40,
    [switch]$Profile   # also record 200 frames after 300 warm-up (HE_PROFILE_CAPTURE) -> raw\<label>.profile.json; the dump comes at frame 700
)
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$img = Join-Path $here "img"; $raw = Join-Path $here "raw"
New-Item -ItemType Directory -Force $img, $raw | Out-Null
$cfg = "F:\hw384t\scratch25\cfg"
New-Item -ItemType Directory -Force $cfg | Out-Null
'{ "RHI": 3 }' | Set-Content -Encoding ascii (Join-Path $cfg "config.json")

# Nothing from an earlier run may leak into this one (the env is process-wide).
Get-ChildItem Env: | Where-Object { $_.Name -like 'HE_*' } | ForEach-Object { Remove-Item "Env:$($_.Name)" }
$bmp = Join-Path $img "$Label.bmp"
Remove-Item $bmp -ErrorAction SilentlyContinue
$vars = @{
    HE_HIDDEN_WINDOW = "1"; HE_BACKGROUND_FPS = "0"; HE_CONFIG_DIR = $cfg; HE_SKY_TIME = "30"; HE_COLLAB_OFFLINE = "1"
    HE_DUMP_PATH = $bmp; HE_DUMP_QUIT = "1"; HE_DUMP_RHI = "D3D12"; HE_DUMP_FRAMES = "$Frames"
    HE_DUMP_SKYTEST = "1"; HE_DUMP_COVERAGE = "0"; HE_DUMP_CLOUDMODE = "0"; HE_DUMP_CLOUDSHADOWS = "0"; HE_DUMP_AA = "0"
    HE_DUMP_RENDERPATH = "1"; HE_SHADOW_CACHE = "0"
}
if ($DebugLayer) { $vars.HE_GPU_DEBUG = "1" }
if ($Profile) {
    $vars.HE_DUMP_FRAMES = "700"; $vars.HE_PROFILE_CAPTURE = "200"; $vars.HE_PROFILE_WARMUP = "300"; $vars.HE_PROFILE_COUNTERS = "0"
    $vars.HE_PROFILE_VSYNC = "off"; $vars.HE_PROFILE_NOTE = $Label
    $profBefore = @(Get-ChildItem (Join-Path (Split-Path -Parent $Editor) "dumps\profile_*.json") -ErrorAction SilentlyContinue | ForEach-Object Name)
}
foreach ($kv in $Env) { $k, $v = $kv -split '=', 2; $vars[$k] = $v }
foreach ($k in $vars.Keys) { Set-Item "Env:$k" $vars[$k] }

$dir = Split-Path -Parent $Editor
$log = Join-Path $dir "HorizonEngine.log"
Remove-Item $log -ErrorAction SilentlyContinue   # a poll on the old log would close the new editor (memory: editor-log-stdout-buffered)
$p = Start-Process -FilePath $Editor -WorkingDirectory $dir -PassThru
$t0 = Get-Date; $done = $false
while (((Get-Date) - $t0).TotalSeconds -lt 240 -and -not $p.HasExited) {
    Start-Sleep -Milliseconds 500
    # HE_DUMP_GPUTIME renders its frames after the dump and logs its median last: wait for that line instead.
    $until = if ($vars.ContainsKey("HE_DUMP_GPUTIME")) { "HE_DUMP_GPUTIME \d+x\d+" } else { "frame dumped" }
    if ((Test-Path $log) -and (Select-String -Path $log -Pattern $until -Quiet)) { $done = $true; Start-Sleep -Seconds 2; break }
}
if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force }
Start-Sleep -Milliseconds 500
if (Test-Path $log) { Copy-Item $log (Join-Path $raw "$Label.log") -Force }
Get-ChildItem Env: | Where-Object { $_.Name -like 'HE_*' } | ForEach-Object { Remove-Item "Env:$($_.Name)" }
if ($Profile) {
    $new = Get-ChildItem (Join-Path $dir "dumps\profile_*.json") -ErrorAction SilentlyContinue | Where-Object { $profBefore -notcontains $_.Name } | Sort-Object LastWriteTime | Select-Object -Last 1
    if ($new) { Copy-Item $new.FullName (Join-Path $raw "$Label.profile.json") -Force } else { "no profile dump for $Label" }
}
$txt = if (Test-Path (Join-Path $raw "$Label.log")) { Get-Content (Join-Path $raw "$Label.log") -Raw } else { "" }
"{0}: dumped={1} bmp={2} seconds={3} folOn={4} folLines={5} folMismatch={6} dbgWarn={7} dbgErr={8}" -f $Label, $done, (Test-Path $bmp), [int]((Get-Date) - $t0).TotalSeconds,
    ([regex]::Matches($txt, 'foliage on the GPU')).Count, ([regex]::Matches($txt, 'foliage cull frame \d+')).Count,
    ([regex]::Matches($txt, 'foliage cull frame [^\r\n]*MISMATCH')).Count,
    ([regex]::Matches($txt, '\[ WARN\][^\r\n]*D3D12 debug layer:')).Count, ([regex]::Matches($txt, '\[ERROR\][^\r\n]*D3D12 debug layer:')).Count
