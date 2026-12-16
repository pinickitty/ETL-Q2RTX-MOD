# Runs q2rtx.exe on a list of maps with the mod's own "levelshots" tool, waits
# for its last line in the log, then stops the game by PID. One game at a time.
param(
    [Parameter(Mandatory)] [string[]] $Maps,
    [string] $Log = 'et_step1',
    [int] $TimeoutSec = 180,
    [string[]] $Extra = @()
)
$d = (Resolve-Path "$PSScriptRoot\..\..").Path
$logfile = "$d\baseq2\logs\$Log.log"
Remove-Item $logfile -ErrorAction SilentlyContinue
# in a window, not full screen: the desktop stays usable while it runs
$a = @('+set','developer','1','+set','logfile_name',$Log,'+set','logfile_flush','2','+set','vid_fullscreen','0','+set','deathmatch','1') + $Extra + @('+levelshots','force') + $Maps
# a crash writes Q2RTX_CrashReportNN.txt beside the exe instead of asking (windows/debug.c)
$env:Q2RTX_CRASH_REPORT = '1'
$p = Start-Process -FilePath "$d\q2rtx.exe" -ArgumentList $a -WorkingDirectory $d -PassThru
try { $p.PriorityClass = 'BelowNormal' } catch {}
$deadline = (Get-Date).AddSeconds($TimeoutSec)
$state = 'timeout'
while ((Get-Date) -lt $deadline) {
    Start-Sleep -Seconds 2
    if ($p.HasExited) { $state = "exited on its own, code $($p.ExitCode)"; break }
    if (Test-Path $logfile) {
        $t = Get-Content $logfile -Raw -ErrorAction SilentlyContinue
        if ($t -match 'Levelshots: \d+ written, \d+ failed') { $state = 'finished'; Start-Sleep -Seconds 2; break }
        if ($t -match 'Levelshots: nothing to do|Not on a map') { $state = 'nothing to do'; break }
    }
}
if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force; Start-Sleep -Seconds 1 }
"state=$state pid=$($p.Id) seconds=$([int]((Get-Date) - $p.StartTime).TotalSeconds)"
