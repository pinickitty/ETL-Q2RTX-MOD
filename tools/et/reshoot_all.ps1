# All ten comparison cameras on all 16 maps, stock ET: Legacy (evidence\hd_ref_v<N>) then this build
# (evidence\trial\hd<N>), one game at a time; each harness stops its game by PID on its own timeout.
param([int[]] $StockViews = (0..9), [int[]] $OurViews = (0..9))
$root = Split-Path (Resolve-Path "$PSScriptRoot\..\..").Path -Parent   # the folder the repo sits in (evidence\, etl_ref\)
$log = "$root\evidence\reshoot_all.log"
function Say($t) { "$(Get-Date -Format 'HH:mm:ss') $t" | Tee-Object -FilePath $log -Append }
foreach ($v in $StockViews) {
    if ($v -eq 0) { $r = & "$PSScriptRoot\etl_ref_shots.ps1" -OutName 'hd_ref_v0' }
    elseif ($v -le 5) { $r = & "$PSScriptRoot\etl_ref_shots.ps1" -View $v -OutName "hd_ref_v$v" }
    else { $r = & "$PSScriptRoot\etl_ref_shots.ps1" -CamFile "$PSScriptRoot\et_extra_cams.txt" -Slot $v -OutName "hd_ref_v$v" }
    Say "stock view ${v}: $($r -join ' | ')"
}
foreach ($v in $OurViews) {
    if ($v -le 5) { $r = & "$PSScriptRoot\trial_shots.ps1" -Name "hd$v" -Maps (Get-ChildItem "$root\evidence\ref" -Filter *.jpg | ForEach-Object BaseName) -View $v | Select-Object -First 3 }
    else { $r = & "$PSScriptRoot\extra_shots.ps1" -Name 'hd' -Slots $v }
    $n = (Get-ChildItem "$root\evidence\trial\hd$v" -Filter *.jpg -ErrorAction SilentlyContinue).Count
    Say "our view ${v}: $n pictures $($r -join ' | ')"
}
Say 'DONE'
