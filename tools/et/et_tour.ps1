# Shows ET maps with a moving camera, to watch foliage, lamps and fog in motion.
# Each map is shown from a few places; at each the view pans and side-steps.
# Nothing is written. One game at a time; it closes itself when the tour ends.
#   .\et_tour.ps1                                  the seven tree-heavy maps
#   .\et_tour.ps1 -Maps radar,oasis -Seconds 20    your own list, longer at each place
#   .\et_tour.ps1 -Extra '+set','pt_dlss','1'      with a setting changed for the run
param(
    [string[]] $Maps = @('radar','fueldump','etl_ice','etl_warbell','oasis','goldrush','etl_supply'),
    [int] $Seconds = 10,      # at each place
    [int] $Stops = 4,         # places per map
    [int] $Pan = 50,          # degrees the view turns each way
    [int] $Strafe = 32,       # units it steps each way
    [string[]] $Extra = @()
)
$timeout = $Maps.Count * ($Stops * $Seconds + 20) + 90
& "$PSScriptRoot\run_levelshots.ps1" -Maps ($Maps | ForEach-Object { "et/$_" }) -Log 'et_tour' -TimeoutSec $timeout `
    -Extra (@('+set','levelshot_tour',"$Seconds",'+set','levelshot_tour_stops',"$Stops",
              '+set','levelshot_tour_pan',"$Pan",'+set','levelshot_tour_strafe',"$Strafe") + $Extra)
