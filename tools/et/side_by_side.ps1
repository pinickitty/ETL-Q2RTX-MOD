# Sheets of stock ET: Legacy (top) against this build (bottom), four maps a sheet.
#   -Ours  folder our pictures are read from (default evidence\step1)
#   -Out   name the sheets start with, written to evidence\compare\<Out>N.jpg
param(
    [string[]] $Maps = @('battery','fueldump','goldrush','oasis','radar','railgun','etl_adlernest','etl_base','etl_beach','etl_bergen','etl_braundorf','etl_frostbite','etl_ice','etl_sp_delivery','etl_supply','etl_warbell'),
    [string] $Ours = '',
    [string] $Out = 'compare',
    [string] $Label = 'this build',
    [string] $Ref = ''               # folder the stock pictures are read from (default evidence\ref)
)
$root = Split-Path (Resolve-Path "$PSScriptRoot\..\..").Path -Parent   # the folder the repo sits in (evidence\, etl_ref\)
if (-not $Ours) { $Ours = "$root\evidence\step1" }
if (-not $Ref) { $Ref = "$root\evidence\ref" }
$dst = "$root\evidence\compare"; New-Item -ItemType Directory -Force $dst | Out-Null
Add-Type -AssemblyName System.Drawing
$font = New-Object System.Drawing.Font('Segoe UI', 11)
for ($s = 0; $s * 4 -lt $Maps.Count; $s++) {
    $sheet = New-Object System.Drawing.Bitmap(1920, 760)
    $g = [System.Drawing.Graphics]::FromImage($sheet); $g.Clear([System.Drawing.Color]::FromArgb(20, 20, 20)); $g.InterpolationMode = 'HighQualityBicubic'
    for ($i = 0; $i -lt 4 -and $s * 4 + $i -lt $Maps.Count; $i++) {
        $m = $Maps[$s * 4 + $i]; $row = 0
        foreach ($pair in @(@("$Ref\$m.jpg", 'stock ET: Legacy'), @("$Ours\$m.jpg", $Label))) {
            if (Test-Path $pair[0]) {
                $im = [System.Drawing.Image]::FromFile($pair[0]); $g.DrawImage($im, $i * 480, $row * 380 + 20, 480, 360); $im.Dispose()
            }
            $g.DrawString("$m  $($pair[1])", $font, [System.Drawing.Brushes]::White, $i * 480 + 6, $row * 380); $row++
        }
    }
    $g.Dispose(); $f = "$dst\$Out$($s + 1).jpg"; $sheet.Save($f, [System.Drawing.Imaging.ImageFormat]::Jpeg); $sheet.Dispose(); $f
}
