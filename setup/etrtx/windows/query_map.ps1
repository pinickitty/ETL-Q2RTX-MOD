# query_map.ps1 <host:port>: prints the map an ET server runs (one getstatus packet; letters, digits, _ and - only), or nothing
param([string]$Server)
try {
    $i = $Server.LastIndexOf(':'); $h = $Server.Substring(0, $i).Trim('[', ']'); $p = [int]$Server.Substring($i + 1)
    $u = New-Object System.Net.Sockets.UdpClient; $u.Client.ReceiveTimeout = 2000
    $b = [byte[]](255, 255, 255, 255) + [System.Text.Encoding]::ASCII.GetBytes("getstatus`n")
    [void]$u.Send($b, $b.Length, $h, $p)
    $e = New-Object System.Net.IPEndPoint([System.Net.IPAddress]::Any, 0)
    $d = [System.Text.Encoding]::GetEncoding(28591).GetString($u.Receive([ref]$e))
    if ($d -match '\\mapname\\([A-Za-z0-9_\-]+)(\\|\n|$)') { $Matches[1] }
} catch { }
