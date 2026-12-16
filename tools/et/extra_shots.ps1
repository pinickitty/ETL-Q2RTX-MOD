# Our pictures from the comparison's cameras 6 to 9 (tools\et_extra_cams.txt: map slot x y z pitch yaw),
# one map at a time through trial_shots.ps1 with levelshot_camera, into evidence\trial\<Name><slot>\<map>.jpg.
#   -Slots   which of 6..9      -Maps  which maps (default all in the table)
#   -Cfg / -Extra  passed on to trial_shots.ps1
param(
    [string] $Name = 'final',
    [int[]] $Slots = @(6, 7, 8, 9),
    [string[]] $Maps = @(),
    [string[]] $Cfg = @(),
    [string[]] $Extra = @()
)
$root = Split-Path (Resolve-Path "$PSScriptRoot\..\..").Path -Parent   # the folder the repo sits in (evidence\, etl_ref\)
$cams = Get-Content "$PSScriptRoot\et_extra_cams.txt" | Where-Object { $_.Trim() }
foreach ($s in $Slots) {
    foreach ($line in $cams) {
        $f = $line -split ' '
        if ([int]$f[1] -ne $s) { continue }
        if ($Maps.Count -and ($Maps -notcontains $f[0])) { continue }
        $cam = "$($f[2]),$($f[3]),$($f[4]),$($f[5]),$($f[6])"
        $r = & "$PSScriptRoot\trial_shots.ps1" -Name "$Name$s" -Maps $f[0] -Cfg $Cfg -Extra (@('+set', 'levelshot_camera', $cam) + $Extra)
        if ($r -match 'NO PICTURE') { "NO PICTURE: $($f[0]) slot $s" }
    }
}
