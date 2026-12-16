# One map, one burst of full-resolution frames, with extra settings. Prints, for the whole picture
# and for a region (x0,y0,x1,y1 as fractions of the picture), the mean frame-to-frame change per
# channel (of 255) and the share of pixels that changed visibly (more than 30 summed over RGB).
param([string]$Map='goldrush',[string]$Tag='t',[string[]]$Extra=@(),[double[]]$Region=@(0,0,1,1),[int]$Frames=6,[int]$Ms=100,[string]$Keep='')
$d=(Resolve-Path "$PSScriptRoot\..\..").Path; $o="$PSScriptRoot\burst"
Remove-Item "$d\baseq2\levelshots\et\*_b*.jpg" -ErrorAction SilentlyContinue
$r = & "$PSScriptRoot\run_levelshots.ps1" -Maps "et/$Map" -Log 'et_try' -TimeoutSec 150 -Extra (@('+set','levelshot_burst',"$Frames",'+set','levelshot_burst_ms',"$Ms",'+set','levelshot_burst_full','1') + $Extra)
Add-Type -AssemblyName System.Drawing
$prev=$null; $sumAll=0.0; $sumReg=0.0; $hotAll=0.0; $hotReg=0.0; $n=0; $size=''
foreach ($f in (Get-ChildItem "$d\baseq2\levelshots\et\${Map}_b*.jpg" | Sort-Object Name)) {
    if ($Keep) { Copy-Item $f.FullName "$o\${Keep}_$($f.Name)" -Force }
    $im=[System.Drawing.Bitmap]::FromFile($f.FullName)
    $rect=New-Object System.Drawing.Rectangle(0,0,$im.Width,$im.Height)
    $bd=$im.LockBits($rect,[System.Drawing.Imaging.ImageLockMode]::ReadOnly,[System.Drawing.Imaging.PixelFormat]::Format24bppRgb)
    $buf=New-Object byte[] ($bd.Stride*$im.Height); [System.Runtime.InteropServices.Marshal]::Copy($bd.Scan0,$buf,0,$buf.Length); $stride=$bd.Stride; $w=$im.Width; $h=$im.Height
    $im.UnlockBits($bd); $im.Dispose(); $size="${w}x${h}"
    $x0=[int]($Region[0]*$w); $y0=[int]($Region[1]*$h); $x1=[int]($Region[2]*$w); $y1=[int]($Region[3]*$h)
    if ($prev) {
        $a=0L; $b=0L; $nb=0; $na=0; $ha=0; $hb=0
        for ($y=0; $y -lt $h; $y+=3) { $row=$y*$stride; $inY=($y -ge $y0 -and $y -lt $y1)
            for ($x=0; $x -lt $w; $x+=3) { $i=$row+$x*3; $v=[math]::Abs($buf[$i]-$prev[$i])+[math]::Abs($buf[$i+1]-$prev[$i+1])+[math]::Abs($buf[$i+2]-$prev[$i+2]); $a+=$v; $na++; if ($v -gt 30) { $ha++ }
                if ($inY -and $x -ge $x0 -and $x -lt $x1) { $b+=$v; $nb++; if ($v -gt 30) { $hb++ } } } }
        $sumAll += $a/($na*3); $sumReg += $b/([math]::Max($nb,1)*3); $hotAll += 100.0*$ha/$na; $hotReg += 100.0*$hb/[math]::Max($nb,1); $n++
    }
    $prev=$buf
}
$n=[math]::Max($n,1)
"{0,-30} {1} {2}  all: change {3:N2}, {4:N1}% visibly  region: change {5:N2}, {6:N1}% visibly" -f $Tag,$size,($r -replace 'state=finished ',''),($sumAll/$n),($hotAll/$n),($sumReg/$n),($hotReg/$n)
