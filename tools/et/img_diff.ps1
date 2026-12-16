# Which views changed between two runs of trial_shots.ps1, and where: for every
# picture in both evidence\trial\<A><cam> and evidence\trial\<B><cam>, the share
# of pixels whose grey level differs by -Level or more, and the box they lie in.
# Finds a local fault (a decal gone black, a lamp gone out) that a whole-picture
# brightness ratio does not show.
#   -A, -B   run names without the camera number (e.g. ha, final)
#   -Level   how many of 255 levels count as a change (30)
#   -Share   the least share of changed pixels to report (0.002)
param(
    [Parameter(Mandatory)] [string] $A,
    [Parameter(Mandatory)] [string] $B,
    [int] $Level = 30,
    [double] $Share = 0.002,
    [int[]] $Cams = @(0, 1, 2, 3, 4, 5)
)
$root = Split-Path (Resolve-Path "$PSScriptRoot\..\..").Path -Parent   # the folder the repo sits in (evidence\, etl_ref\)
Add-Type -AssemblyName System.Drawing
Add-Type -TypeDefinition @'
using System; using System.Drawing; using System.Drawing.Imaging; using System.Runtime.InteropServices;
public static class ImgDiff {
    static byte[] Grey(string path, out int w, out int h) {
        using (var src = new Bitmap(path)) using (var bmp = new Bitmap(src.Width, src.Height, PixelFormat.Format24bppRgb)) {
            using (var g = Graphics.FromImage(bmp)) g.DrawImage(src, 0, 0, src.Width, src.Height);
            w = bmp.Width; h = bmp.Height;
            var d = bmp.LockBits(new Rectangle(0, 0, w, h), ImageLockMode.ReadOnly, PixelFormat.Format24bppRgb);
            var raw = new byte[d.Stride * h]; Marshal.Copy(d.Scan0, raw, 0, raw.Length); bmp.UnlockBits(d);
            var grey = new byte[w * h];
            for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
                int o = y * d.Stride + x * 3;
                grey[y * w + x] = (byte)((raw[o] * 29 + raw[o + 1] * 150 + raw[o + 2] * 77) >> 8);
            }
            return grey;
        }
    }
    public static string Compare(string a, string b, int level) {
        int wa, ha, wb, hb; var ga = Grey(a, out wa, out ha); var gb = Grey(b, out wb, out hb);
        if (wa != wb || ha != hb) return "size";
        int n = 0, x0 = wa, y0 = ha, x1 = -1, y1 = -1;
        for (int y = 0; y < ha; y++) for (int x = 0; x < wa; x++)
            if (Math.Abs(ga[y * wa + x] - gb[y * wa + x]) >= level) { n++; if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y; }
        return string.Format(System.Globalization.CultureInfo.InvariantCulture, "{0:F4} {1:F2},{2:F2} to {3:F2},{4:F2}", (double)n / (wa * ha),
            (double)x0 / wa, (double)y0 / ha, (double)x1 / wa, (double)y1 / ha);
    }
}
'@ -ReferencedAssemblies System.Drawing
$found = 0
foreach ($v in $Cams) {
    $da = "$root\evidence\trial\$A$v"; $db = "$root\evidence\trial\$B$v"
    if (-not (Test-Path $da) -or -not (Test-Path $db)) { continue }
    foreach ($f in Get-ChildItem $db -Filter *.jpg) {
        if (-not (Test-Path "$da\$($f.Name)")) { continue }
        $r = [ImgDiff]::Compare("$da\$($f.Name)", $f.FullName, $Level)
        if ($r -eq 'size') { "cam $v $($f.BaseName): sizes differ"; continue }
        if ([double]($r -split ' ')[0] -ge $Share) { "cam $v {0,-16} {1}" -f $f.BaseName, $r; $found++ }
    }
}
"$found views changed"
