param([string]$Name, [string]$Root = "F:\hwfg")   # rungamefocus.ps1's output folder (F: on NN-WS03)
# Rendered and shown frames per second from a run's 240-frame stat lines and their time stamps (<Root>\<Name>.log):
# a DLSS-G or XeSS-FG run's own count (HE_DLSS_FG_STATS / HE_XESS_FG_STATS) where it has one, else FSR's
# (HE_FSR_FG_STATS, shown = rendered + generated). The first two intervals (start-up, the swapchain switch) are left
# out; median over the rest.
$lines = Get-Content "$Root\$Name.log"
$dlssRun = [bool]($lines | Where-Object { $_ -match '(DLSS-G|XeSS-FG) \(on\)' } | Select-Object -First 1)
$pts = foreach ($l in $lines) {
    if ($l -notmatch '^\[(\d\d):(\d\d):(\d\d)\.(\d+)\]') { continue }
    $t = [int]$matches[1]*3600 + [int]$matches[2]*60 + [int]$matches[3] + [double]("0." + $matches[4])
    if ($dlssRun -and $l -match '(?:DLSS-G|XeSS-FG) \(on\): (\d+) shown / (\d+) rendered') {
        [pscustomobject]@{ t = $t; shown = [double]$matches[1]; rendered = [double]$matches[2] }
    } elseif (-not $dlssRun -and $l -match 'frames \(FG (on|off)\): (\d+) generated / (\d+) rendered') {
        [pscustomobject]@{ t = $t; shown = [double]$matches[3] + [double]$matches[2]; rendered = [double]$matches[3] }
    }
}
$pts = @($pts | Select-Object -Skip 2)
if ($pts.Count -lt 3) { "$Name : too few stat lines ($($pts.Count))"; return }
$r = @(); $s = @()
for ($i = 1; $i -lt $pts.Count; $i++) {
    $dt = $pts[$i].t - $pts[$i-1].t; if ($dt -le 0) { continue }
    $r += ($pts[$i].rendered - $pts[$i-1].rendered) / $dt
    $s += ($pts[$i].shown - $pts[$i-1].shown) / $dt
}
$med = { param($a) $b = $a | Sort-Object; $b[[int][Math]::Floor($b.Count / 2)] }
"{0}: {1} intervals, rendered {2:N0} fps, shown {3:N0} fps, shown/rendered {4:N2} (median)" -f $Name, $r.Count, (& $med $r), (& $med $s), ((& $med $s) / (& $med $r))
