param([string]$Name, [string]$Dir, [string]$Extra = "", [int]$Seconds = 20)
# Frame generation MEASUREMENT run (owner's OK, 28.11.): the exported game in $Dir started IN FRONT (DLSS-G only
# interpolates for the foreground window), foreground sampled every 0.5 s, closed by WM_CLOSE, then the window that had
# the focus before gets it back. The log goes to C:\hwfg\<Name>.log.
Get-ChildItem env: | Where-Object { $_.Name -like 'HE_*' } | ForEach-Object { Remove-Item "env:$($_.Name)" }
$env:HE_COLLAB_OFFLINE = "1"; $env:HE_NET_LOOPBACK_ONLY = "1"; $env:SDL_WINDOW_ACTIVATE_WHEN_SHOWN = "1"
$env:HE_FSR_FG_STATS = "1"; $env:HE_DLSS_FG_STATS = "1"
$appdata = "C:\hwfg\ad_$Name"; if (Test-Path $appdata) { Remove-Item -Recurse -Force $appdata }
New-Item -ItemType Directory -Force $appdata | Out-Null; $env:APPDATA = $appdata
foreach ($kv in ($Extra -split ' ' | Where-Object { $_ })) { $k, $v = $kv -split '=', 2; Set-Item "env:$k" $v }
Add-Type -Namespace W -Name F -MemberDefinition @'
[DllImport("user32.dll")] public static extern System.IntPtr GetForegroundWindow();
[DllImport("user32.dll")] public static extern bool SetForegroundWindow(System.IntPtr h);
[DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(System.IntPtr h, out uint pid);
'@ -ErrorAction SilentlyContinue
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
}
$closed = $false; if (-not $p.HasExited) { $closed = $p.CloseMainWindow() }
$clean = $p.WaitForExit(15000)
if (-not $clean) { Stop-Process -Id $p.Id -Force; Start-Sleep -Milliseconds 500 }
if ($before -ne [IntPtr]::Zero) { [W.F]::SetForegroundWindow($before) | Out-Null }
Copy-Item $log "C:\hwfg\$Name.log" -ErrorAction SilentlyContinue
"$Name : foreground $front/$samples samples, exit code=$(if ($clean) { $p.ExitCode } else { 'killed' })"
