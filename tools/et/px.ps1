# Mean colour of small patches of a picture, for comparing regions of two shots.
#   tools\px.ps1 -Files a.jpg,b.jpg -Points '0.12,0.45;0.30,0.30'
# Points are fractions of width and height; each patch is 17 x 17 pixels, sampled every 4.
param(
    [Parameter(Mandatory = $true)][string[]]$Files,
    [Parameter(Mandatory = $true)][string]$Points,
    [string[]]$Labels
)
Add-Type -AssemblyName System.Drawing
$pts = $Points -split ';' | ForEach-Object { $xy = $_ -split ','; , @([double]$xy[0], [double]$xy[1]) }
for ($i = 0; $i -lt $Files.Count; $i++) {
    $f = $Files[$i]
    $label = if ($Labels -and $i -lt $Labels.Count) { $Labels[$i] } else { Split-Path (Split-Path $f -Parent) -Leaf }
    if (-not (Test-Path $f)) { "{0,-10} missing" -f $label; continue }
    $im = [System.Drawing.Bitmap]::FromFile($f)
    $out = @()
    foreach ($p in $pts) {
        $r = 0; $g = 0; $b = 0; $n = 0
        for ($dy = -8; $dy -le 8; $dy += 4) {
            for ($dx = -8; $dx -le 8; $dx += 4) {
                $x = [math]::Max(0, [math]::Min($im.Width - 1, [int]($im.Width * $p[0]) + $dx))
                $y = [math]::Max(0, [math]::Min($im.Height - 1, [int]($im.Height * $p[1]) + $dy))
                $c = $im.GetPixel($x, $y)
                $r += $c.R; $g += $c.G; $b += $c.B; $n++
            }
        }
        $out += "({0,3:N0} {1,3:N0} {2,3:N0})" -f ($r / $n), ($g / $n), ($b / $n)
    }
    $im.Dispose()
    "{0,-10} {1}" -f $label, ($out -join '  ')
}
