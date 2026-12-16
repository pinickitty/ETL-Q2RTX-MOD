# Reference pictures from the stock ET: Legacy renderer, from the camera each map's levelshot uses.
# Runs the clean ET: Legacy in etl_ref (its own home folder, so your own ET profile is not touched),
# one map after another, and writes evidence\ref\<map>.jpg. One game at a time; stopped by PID on timeout.
param(
    [string[]] $Maps = @(),          # empty = all 16
    [int] $LoadFrames = 500,         # frames waited after a map starts, before the camera is placed
    [int] $SettleFrames = 180,
    [int] $TimeoutSec = 0,
    [switch] $PickOnly,              # no game: choose again among the pictures already taken
    [int] $View = 0,                 # above 0: each map's Nth limbo camera (levelshot_view), into evidence\ref_v<N>
    [string] $OutName = '',          # a folder name under evidence\ to write to instead (for trials)
    [string[]] $Extra = @(),         # more arguments for the game, e.g. '+set','r_lightmap','1' (its lightmaps alone)
    [string] $CamFile = '',          # lines 'map x y z pitch yaw' to shoot from instead of the maps' own cameras
    [int] $Slot = 0                  # with -CamFile: only lines 'map slot x y z pitch yaw' of this slot (tools\et_extra_cams.txt)
)
$root = Split-Path (Resolve-Path "$PSScriptRoot\..\..").Path -Parent   # the folder the repo sits in (evidence\, etl_ref\)
$ref = "$root\etl_ref"; $home2 = "$ref\home"; $out = "$root\evidence\ref"
New-Item -ItemType Directory -Force $out, $home2 | Out-Null
if ($View -gt 0) { $out = "$root\evidence\ref_v$View"; New-Item -ItemType Directory -Force $out | Out-Null }
if ($OutName) { $out = "$root\evidence\$OutName"; New-Item -ItemType Directory -Force $out | Out-Null }
if ($CamFile) {
    $cams = Get-Content $CamFile | Where-Object { $_.Trim() } | ForEach-Object { $f = $_ -split ' '
        if ($Slot -gt 0) { if ([int]$f[1] -eq $Slot) { "$($f[0]) $($f[2]) $($f[3]) $($f[4]) $($f[5]) $($f[6])" } } else { $_ } }
} else {
    $cams = & python -I "$PSScriptRoot\et_cameras.py" "$((Resolve-Path "$PSScriptRoot\..\..").Path)\etmain" $View
}
$lines = @('// written by tools\etl_ref_shots.ps1', 'set cg_draw2D 0', 'set cg_drawGun 0', 'set cg_drawCrosshair 0', 'set cg_fov 90',
           'set cg_drawFPS 0', 'set cg_announcer 0', 'set cg_atmosphericEffects 0', 'set cg_crosshairAlpha 0', 'set cg_crosshairAlphaAlt 0', 'set cg_crosshairSize 0', 'set r_fullscreen 0')
$n = 0
foreach ($c in $cams) {
    $f = $c -split ' '
    if ($Maps.Count -and ($Maps -notcontains $f[0])) { continue }
    $lines += "set refm$n `"devmap $($f[0]); wait $LoadFrames; team s; wait 60; setviewpos $($f[1]) $($f[2]) $($f[3]) $($f[4]) $($f[5]) 0 1; wait $SettleFrames; screenshotJPEG ref_$($f[0])_a; wait 20; openlimbomenu; wait 40; screenshotJPEG ref_$($f[0])_b; wait 20; openlimbomenu; wait 10; vstr refm$($n+1)`""
    $n++
}
$lines += "set refm$n `"quit`""; $lines += 'vstr refm0'
Set-Content -Path "$ref\etmain\ref_shots.cfg" -Value $lines -Encoding ascii
$state = "pictures already taken"
if (-not $PickOnly) {
Remove-Item "$home2\legacy\screenshots\ref_*.jpg" -ErrorAction SilentlyContinue
if (-not $TimeoutSec) { $TimeoutSec = 60 + $n * 45 }
$a = @('+set','fs_homepath',"`"$home2`"",'+set','com_ignorecrash','1','+set','cl_autoupdate','0','+set','com_introplayed','1',
       '+set','r_fullscreen','0','+set','r_mode','-1','+set','r_customwidth','960','+set','r_customheight','720',
       '+set','s_initsound','0','+set','sv_pure','0','+set','com_maxfps','60','+set','developer','0') + $Extra + @('+exec','ref_shots.cfg')
$p = Start-Process -FilePath "$ref\etl.exe" -ArgumentList $a -WorkingDirectory $ref -PassThru
try { $p.PriorityClass = 'BelowNormal' } catch {}
$deadline = (Get-Date).AddSeconds($TimeoutSec); $state = 'timeout'
while ((Get-Date) -lt $deadline) { Start-Sleep -Seconds 2; if ($p.HasExited) { $state = "exited, code $($p.ExitCode)"; break } }
if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
}
# The team menu is up in one of each map's two pictures: keep the one that looks least like it
# (tools\limbo_menu_template.jpg, compared over the menu's right-hand panel, which is the same on every map).
Add-Type -AssemblyName System.Drawing
function Get-Thumb([string] $file) {
    $im = [System.Drawing.Image]::FromFile($file); $t = New-Object System.Drawing.Bitmap(32, 24)
    $g = [System.Drawing.Graphics]::FromImage($t); $g.DrawImage($im, 0, 0, 32, 24); $g.Dispose(); $im.Dispose(); $t
}
function Get-MenuDistance([string] $file, $menu) {
    $t = Get-Thumb $file; $sum = 0
    for ($y = 0; $y -lt 24; $y++) { for ($x = 22; $x -lt 32; $x++) {
        $a = $t.GetPixel($x, $y); $b = $menu.GetPixel($x, $y)
        $sum += [math]::Abs($a.R - $b.R) + [math]::Abs($a.G - $b.G) + [math]::Abs($a.B - $b.B) } }
    $t.Dispose(); $sum / 720
}
$menu = Get-Thumb "$PSScriptRoot\limbo_menu_template.jpg"
$got = 0; $shots = "$home2\legacy\screenshots"
Get-ChildItem "$shots\ref_*_a.jpg" -ErrorAction SilentlyContinue | ForEach-Object {
    $m = $_.Name -replace '^ref_', '' -replace '_a\.jpg$', ''
    $b = "$shots\ref_${m}_b.jpg"; $pick = $_.FullName; $da = Get-MenuDistance $_.FullName $menu
    if (Test-Path $b) { $db = Get-MenuDistance $b $menu; if ($db -gt $da) { $pick = $b; $da = $db } }
    if ($da -lt 25) { "WARNING: $m still shows the team menu (distance $([math]::Round($da)))" }
    Copy-Item $pick "$out\$m.jpg" -Force; $got++ }
$menu.Dispose()
"etl reference: $state, $got of $n pictures"
