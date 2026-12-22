# Step 27 (topic 384): one headless HE_DUMP capture on OpenGL (private config dir, hidden window). Default scene = the shadow-instancing
# witness (a floor + seven default cubes with long shadows: the picture that reacts to every caster the shadow pass draws).
#
#   capdump27.ps1 -Label <name> [-Editor <exe>] [-Env "K=V","K=V"]
#
# Output: img\<label>.bmp, raw\<label>.log (the editor's log, copied). The editor is killed once its log says "frame dumped".
# Every run starts from the same HE_* environment (none), so nothing leaks from the call before (memory: capture-env-leaks-within-one-call).
param(
    [Parameter(Mandatory)][string]$Label,
    [string]$Editor = "F:\hw384t\deploy\Editor\HorizonEditor.exe",
    [string[]]$Env = @(),
    [int]$Frames = 24
)
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$img = Join-Path $here "img"; $raw = Join-Path $here "raw"
New-Item -ItemType Directory -Force $img, $raw | Out-Null
$cfg = "F:\hw384t\scratch27\cfgdump"
New-Item -ItemType Directory -Force $cfg | Out-Null
'{ "RHI": 0 }' | Set-Content -Encoding ascii (Join-Path $cfg "config.json")

Get-ChildItem Env: | Where-Object { $_.Name -like 'HE_*' } | ForEach-Object { Remove-Item "Env:$($_.Name)" }
$bmp = Join-Path $img "$Label.bmp"
Remove-Item $bmp -ErrorAction SilentlyContinue
$vars = @{
    HE_HIDDEN_WINDOW = "1"; HE_BACKGROUND_FPS = "0"; HE_CONFIG_DIR = $cfg; HE_SKY_TIME = "30"
    HE_DUMP_PATH = $bmp; HE_DUMP_QUIT = "1"; HE_DUMP_RHI = "OpenGL"; HE_DUMP_FRAMES = "$Frames"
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
"{0}: dumped={1} bmp={2} seconds={3} cullLines={4} cullMismatch={5} instLines={6} instMismatch={7} cameraGpu={8} shadowGpu={9} errors={10} glDebug={11}" -f $Label, $done, (Test-Path $bmp), [int]((Get-Date) - $t0).TotalSeconds,
    ([regex]::Matches($txt, 'GPU cull frame \d+')).Count, ([regex]::Matches($txt, 'GPU cull frame [^\r\n]*MISMATCH')).Count,
    ([regex]::Matches($txt, 'GPU Instances table frame')).Count, ([regex]::Matches($txt, 'GPU Instances table frame [^\r\n]*MISMATCH')).Count,
    ([regex]::Matches($txt, 'the camera culls \d+ of \d+ static meshes on the GPU')).Count,
    ([regex]::Matches($txt, '\d+ shadow views cull \d+ static meshes on the GPU')).Count,
    ([regex]::Matches($txt, '\[ERROR\]')).Count, ([regex]::Matches($txt, 'OpenGL debug \[(HIGH|MEDIUM)\]')).Count
