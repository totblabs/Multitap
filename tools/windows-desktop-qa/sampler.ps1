# Once a minute: what the Host's programs, the app and Windows' own desktop programs hold. <Out>\samples.csv; stopped by run.ps1.
param([Parameter(Mandatory)][string]$Out, [int]$Broker = 0)
Add-Type -Namespace Probe -Name Gui -MemberDefinition '[DllImport("user32.dll")] public static extern uint GetGuiResources(IntPtr process, uint flags);'
$file = Join-Path $Out 'samples.csv'; 'time,what,privateMB,handles,threads,gdi,user,count' | Set-Content -LiteralPath $file -Encoding ASCII
$service = (Get-CimInstance Win32_Service -Filter "Name='MultitapHost'").ProcessId
while ($true) {
  $time = (Get-Date).ToUniversalTime().ToString('s'); $all = Get-Process; $rows = @{ windows = @(0, 0, 0, 0, 0, 0) }
  foreach ($p in $all) {
    $what = if ($p.Id -eq $service) { 'host-service' } elseif ($p.Id -eq $Broker) { 'server' } elseif ($p.ProcessName -eq 'MultitapHost') { 'host-workers' } elseif ($p.ProcessName -in 'explorer', 'dwm', 'WUDFHost', 'MultitapHostSettings', 'Multitap') { $p.ProcessName } else { $null }
    # The arrays themselves: one taken out of an "if" would be a copy.
    $total = $rows['windows']
    $total[0] += $p.PrivateMemorySize64 / 1MB; $total[1] += $p.HandleCount; $total[2] += $p.Threads.Count; $total[5]++
    if (-not $what) { continue }
    if (-not $rows.ContainsKey($what)) { $rows[$what] = @(0, 0, 0, 0, 0, 0) }; $row = $rows[$what]
    $row[0] += $p.PrivateMemorySize64 / 1MB; $row[1] += $p.HandleCount; $row[2] += $p.Threads.Count; $row[5]++
    try { $row[3] += [Probe.Gui]::GetGuiResources($p.Handle, 0); $row[4] += [Probe.Gui]::GetGuiResources($p.Handle, 1) } catch { }
  }
  foreach ($what in $rows.Keys) { $r = $rows[$what]; '{0},{1},{2:0.0},{3},{4},{5},{6},{7}' -f $time, $what, $r[0], $r[1], $r[2], $r[3], $r[4], $r[5] | Add-Content -LiteralPath $file -Encoding ASCII }
  Start-Sleep 60
}
