param([string]$Name, [string]$Dir, [string]$Extra = "", [int]$Seconds = 20, [switch]$Background, [int]$ShotAt = 0,
      [string]$Root = "F:\hwfg")   # witness output lives on F: on NN-WS03 (nothing new under C:\)
# Frame generation MEASUREMENT run (owner's OK, 28.11.): the exported game in $Dir started IN FRONT (DLSS-G only
# interpolates for the foreground window), foreground sampled every 0.5 s, closed by WM_CLOSE, then the window that had
# the focus before gets it back. -Background: started without taking the focus (checks, not measurements).
# The log goes to <Root>\<Name>.log.
Get-ChildItem env: | Where-Object { $_.Name -like 'HE_*' } | ForEach-Object { Remove-Item "env:$($_.Name)" }
$env:HE_COLLAB_OFFLINE = "1"; $env:HE_NET_LOOPBACK_ONLY = "1"; $env:SDL_WINDOW_ACTIVATE_WHEN_SHOWN = $(if ($Background) { "0" } else { "1" })
$env:HE_FSR_FG_STATS = "1"; $env:HE_DLSS_FG_STATS = "1"; $env:HE_XESS_FG_STATS = "1"
$appdata = "$Root\ad_$Name"; if (Test-Path $appdata) { Remove-Item -Recurse -Force $appdata }
New-Item -ItemType Directory -Force $appdata | Out-Null; $env:APPDATA = $appdata
foreach ($kv in ($Extra -split ' ' | Where-Object { $_ })) { $k, $v = $kv -split '=', 2; Set-Item "env:$k" $v }
Add-Type -Namespace W -Name F -MemberDefinition @'
[DllImport("user32.dll")] public static extern System.IntPtr GetForegroundWindow();
[DllImport("user32.dll")] public static extern bool SetForegroundWindow(System.IntPtr h);
[DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(System.IntPtr h, out uint pid);
[DllImport("user32.dll")] public static extern bool PrintWindow(System.IntPtr h, System.IntPtr dc, uint f);
[DllImport("user32.dll")] public static extern bool GetClientRect(System.IntPtr h, out RECT r);
[DllImport("user32.dll")] public static extern System.IntPtr SetProcessDpiAwarenessContext(System.IntPtr v);
public struct RECT { public int L, T, R, B; }
'@ -ErrorAction SilentlyContinue
Add-Type -AssemblyName System.Drawing
[W.F]::SetProcessDpiAwarenessContext([IntPtr](-4)) | Out-Null   # physical pixels (NN-WS03 runs at 125 %)
# -ShotAt s: the window's client area (PrintWindow, flip-model safe) to <Root>\<Name>.png that many seconds in.
function Save-Shot($proc, $path) {
    $proc.Refresh(); $h = $proc.MainWindowHandle; if ($h -eq [IntPtr]::Zero) { return }
    $r = New-Object W.F+RECT; [W.F]::GetClientRect($h, [ref]$r) | Out-Null
    $bmp = New-Object System.Drawing.Bitmap ([Math]::Max(1, $r.R)), ([Math]::Max(1, $r.B))
    $g = [System.Drawing.Graphics]::FromImage($bmp); $dc = $g.GetHdc()
    [W.F]::PrintWindow($h, $dc, 3) | Out-Null
    $g.ReleaseHdc($dc); $g.Dispose(); $bmp.Save($path); $bmp.Dispose()
}
$shot = $false
$before = [W.F]::GetForegroundWindow()
$exe = Join-Path $Dir "FgWitness.exe"
$log = Join-Path $Dir "HorizonEngine.log"; Remove-Item $log -ErrorAction SilentlyContinue
$p = Start-Process -FilePath $exe -WorkingDirectory $Dir -PassThru
$front = 0; $samples = 0
$t0 = Get-Date
while (((Get-Date) - $t0).TotalSeconds -lt $Seconds -and -not $p.HasExited) {
    Start-Sleep -Milliseconds 500
    $fpid = 0; [W.F]::GetWindowThreadProcessId([W.F]::GetForegroundWindow(), [ref]$fpid) | Out-Null
    $samples++; if ($fpid -eq $p.Id) { $front++ }
    if ($ShotAt -gt 0 -and -not $shot -and ((Get-Date) - $t0).TotalSeconds -ge $ShotAt) { Save-Shot $p "$Root\$Name.png"; $shot = $true }
}
$closed = $false; if (-not $p.HasExited) { $closed = $p.CloseMainWindow() }
$clean = $p.WaitForExit(15000)
if (-not $clean) { Stop-Process -Id $p.Id -Force; Start-Sleep -Milliseconds 500 }
if (-not $Background -and $before -ne [IntPtr]::Zero) { [W.F]::SetForegroundWindow($before) | Out-Null }
Copy-Item $log "$Root\$Name.log" -ErrorAction SilentlyContinue
"$Name : foreground $front/$samples samples, exit code=$(if ($clean) { $p.ExitCode } else { 'killed' })"
