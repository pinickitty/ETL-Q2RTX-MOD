# Mean brightness (0-255) of each map's picture: stock ET: Legacy against a folder of ours.
param([string] $Ours = '', [string[]] $Maps = @(), [string] $Ref = '')
$root = Split-Path (Resolve-Path "$PSScriptRoot\..\..").Path -Parent   # the folder the repo sits in (evidence\, etl_ref\)
if (-not $Ours) { $Ours = "$root\evidence\step1" } elseif (-not (Test-Path $Ours)) { $Ours = "$root\evidence\trial\$Ours" }
if (-not $Ref) { $Ref = "$root\evidence\ref" }
Add-Type -AssemblyName System.Drawing
function Get-Mean([string] $file) {
    $im = [System.Drawing.Image]::FromFile($file); $t = New-Object System.Drawing.Bitmap(48, 36)
    $g = [System.Drawing.Graphics]::FromImage($t); $g.InterpolationMode = 'HighQualityBilinear'; $g.DrawImage($im, 0, 0, 48, 36); $g.Dispose(); $im.Dispose()
    $sum = 0; for ($y = 4; $y -lt 36; $y++) { for ($x = 0; $x -lt 48; $x++) { $c = $t.GetPixel($x, $y); $sum += 0.299 * $c.R + 0.587 * $c.G + 0.114 * $c.B } }
    $t.Dispose(); $sum / (48 * 32)
}
Get-ChildItem "$Ours\*.jpg" | Where-Object { -not $Maps.Count -or $Maps -contains $_.BaseName } | ForEach-Object {
    $r = "$Ref\$($_.Name)"
    if (Test-Path $r) { $a = Get-Mean $r; $b = Get-Mean $_.FullName
        '{0,-16} stock {1,4:N0}  ours {2,4:N0}  ours/stock {3,5:N2}' -f $_.BaseName, $a, $b, ($b / [math]::Max($a, 1)) } }
