param([string]$In, [string]$Out, [int]$Grid = 24)
# DLSS-G witness scene with a HUD and more for the GPU to do: the FG witness scene ($In, the default cube [1,1] only)
# plus a $Grid x $Grid field of cubes of varying height, and a screen-space canvas (no HorizonCode needed: elements
# without a UI parent belong to the first active canvas) with a half-transparent panel, a bar and text — so DLSS-G's
# UI buffer has content. GPU load itself comes from the export's config (GI, SSR, SSAO, display size).
$j = Get-Content $In -Raw | ConvertFrom-Json
$world = @(7700112, 1)
$next = 2000
function New-Ent($name, $comps) {
    $script:next++
    [pscustomobject]@{ children = @(); components = $comps; name = $name; parent = $world; uuid = @(7700112, $script:next) }
}
$ents = [System.Collections.ArrayList]@($j.entities | Where-Object { $_.name -ne 'BackWall' })   # the field lies behind it
$floor = $ents | Where-Object { $_.name -eq 'Floor' }
if ($floor) { $floor.components.transform.position = @(0, -0.1, -40); $floor.components.transform.scale = @(140, 0.2, 120) }
for ($x = 0; $x -lt $Grid; $x++) {
    for ($z = 0; $z -lt $Grid; $z++) {
        $h = 0.4 + 2.6 * [Math]::Abs([Math]::Sin($x * 0.7 + $z * 1.3))
        $ents.Add((New-Ent "Field_${x}_$z" ([pscustomobject]@{
            mesh = [pscustomobject]@{ asset = @(1, 1); castsShadow = $true; receivesShadow = $true; visible = $true; lodBias = 0 }
            transform = [pscustomobject]@{ position = @((($x - $Grid / 2) * 1.5), ($h / 2), (-6 - $z * 1.5)); rotation = @(0, (($x * 17 + $z * 31) % 90), 0); scale = @(0.8, $h, 0.8) }
        }))) | Out-Null
    }
}
$ents.Add((New-Ent "HUD" ([pscustomobject]@{ uicanvas = [pscustomobject]@{ width = 1280; height = 720; renderMode = 0; active = $true } }))) | Out-Null
function New-El($name, $pos, $size, $layer, $extra) {
    $c = [ordered]@{ uielement = [pscustomobject]@{ position = $pos; size = $size; pivot = @(0, 0); rotation = 0; anchor = 0; layer = $layer; active = $true } }
    foreach ($k in $extra.Keys) { $c[$k] = $extra[$k] }
    New-Ent $name ([pscustomobject]$c)
}
$ents.Add((New-El "HudPanel" @(24, 24) @(420, 132) 0 @{ uiimage = [pscustomobject]@{ material = @(0, 0); tint = @(0.02, 0.04, 0.08, 0.6) } })) | Out-Null
$ents.Add((New-El "HudBar" @(40, 110) @(300, 18) 1 @{ uiimage = [pscustomobject]@{ material = @(0, 0); tint = @(0.15, 0.7, 1.0, 0.9) } })) | Out-Null
$ents.Add((New-El "HudTitle" @(40, 40) @(380, 40) 2 @{ uitext = [pscustomobject]@{ text = "DLSS-G UI witness"; fontSize = 32; color = @(1, 1, 1, 1) } })) | Out-Null
$ents.Add((New-El "HudLine" @(40, 78) @(380, 30) 2 @{ uitext = [pscustomobject]@{ text = "HUD 0123456789 / $($Grid * $Grid) cubes"; fontSize = 22; color = @(0.85, 0.9, 1, 1) } })) | Out-Null
$ents.Add((New-El "Crosshair" @(632, 352) @(16, 16) 0 @{ uiimage = [pscustomobject]@{ material = @(0, 0); tint = @(1, 0.3, 0.2, 0.85) } })) | Out-Null
$j.entities = $ents.ToArray()
$j | ConvertTo-Json -Depth 32 | Out-File -Encoding utf8 $Out
"$Out : $($ents.Count) entities"
