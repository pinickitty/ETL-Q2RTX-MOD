# Takes this build's pictures of some ET maps with settings changed, into evidence\trial\<Name>\,
# then builds sheets against stock ET: Legacy (evidence\compare\<Name>N.jpg).
#   -Extra   command-line settings, e.g. '+set','cl_et_fog','0.5'
#   -Cfg     lines added to the end of maps\et.cfg for this run only (it is put back afterwards);
#            needed for a setting et.cfg itself sets, e.g. 'mapcvar pt_mask_lod 0'
param(
    [Parameter(Mandatory)] [string] $Name,
    [string[]] $Maps = @('etl_warbell','etl_ice','fueldump','goldrush'),
    [string[]] $Extra = @(),
    [string[]] $Cfg = @(),
    [int] $TimeoutSec = 0,
    [int] $View = 0                  # above 0: each map's Nth limbo camera, against evidence\ref_v<N>
)
$d = (Resolve-Path "$PSScriptRoot\..\..").Path; $root = Split-Path $d -Parent
$dst = "$root\evidence\trial\$Name"; New-Item -ItemType Directory -Force $dst | Out-Null
if (-not $TimeoutSec) { $TimeoutSec = 60 + $Maps.Count * 25 }
$refdir = "$root\evidence\ref"
if ($View -gt 0) { $Extra = @('+set', 'levelshot_view', "$View") + $Extra; $refdir = "$root\evidence\ref_v$View" }
# (a picture left from an earlier run would be copied as this run's if the game wrote none)
foreach ($m in $Maps) { Remove-Item "$d\baseq2\levelshots\et\$m.jpg" -Force -ErrorAction SilentlyContinue; Remove-Item "$dst\$m.jpg" -Force -ErrorAction SilentlyContinue }
$cfgfile = "$d\baseq2\maps\et.cfg"; $saved = [IO.File]::ReadAllBytes($cfgfile)
try {
    if ($Cfg.Count) { Add-Content -Path $cfgfile -Value (@('') + $Cfg) -Encoding ascii }
    & "$PSScriptRoot\run_levelshots.ps1" -Maps ($Maps | ForEach-Object { "et/$_" }) -Log 'et_trial' -TimeoutSec $TimeoutSec -Extra $Extra | Out-Null
} finally { [IO.File]::WriteAllBytes($cfgfile, $saved) }
foreach ($m in $Maps) { Copy-Item "$d\baseq2\levelshots\et\$m.jpg" "$dst\$m.jpg" -Force -ErrorAction SilentlyContinue }
foreach ($m in $Maps) { if (-not (Test-Path "$dst\$m.jpg")) { "NO PICTURE WRITTEN for $m" } }
(Get-Content "$d\baseq2\logs\et_trial.log" | Select-String -Pattern 'Levelshots: \d+ written|ERROR').Line | ForEach-Object { $_ -replace '^\[[^\]]+\] ', '' }
& "$PSScriptRoot\side_by_side.ps1" -Maps $Maps -Ours $dst -Out $Name -Label $Name -Ref $refdir
