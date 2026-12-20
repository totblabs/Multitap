# The person's default printer around connections (run.ps1 -App ... -Devices defaults): what Windows has written down for
# the signed-in person, at every change, without asking the spooler (asking may already change the answer).
Add-Type -Namespace Probe -Name Printers -MemberDefinition @'
[DllImport("winspool.drv", CharSet = CharSet.Unicode, SetLastError = true)] static extern bool GetDefaultPrinter(System.Text.StringBuilder name, ref int size);
[DllImport("winspool.drv", CharSet = CharSet.Unicode, SetLastError = true)] static extern bool SetDefaultPrinter(string name);
public static string Default() { var size = 512; var name = new System.Text.StringBuilder(size); return GetDefaultPrinter(name, ref size) ? name.ToString() : "none (" + System.Runtime.InteropServices.Marshal.GetLastWin32Error() + ")"; }
public static string Choose(string name) { return SetDefaultPrinter(name) ? "ok" : "error " + System.Runtime.InteropServices.Marshal.GetLastWin32Error(); }
'@
function Ours { @(Get-ChildItem $queues -Name | Where-Object { $_ -like 'Multitap*' }) }
$mine = 'HKCU:\Software\Microsoft\Windows NT\CurrentVersion\Windows'; $queues = 'HKLM:\SYSTEM\CurrentControlSet\Control\Print\Printers'
$record = Join-Path $env:LOCALAPPDATA 'Multitap\Host\print-default.state'
function Written { $v = Get-ItemProperty $mine; $r = try { & { $s = [IO.File]::Open($record, 'Open', 'Read', 'ReadWrite,Delete'); try { ((New-Object IO.StreamReader $s).ReadToEnd() | ConvertFrom-Json).previous } finally { $s.Dispose() } } } catch { '-' }
  "default=$("$($v.Device)".Split(',')[0]) mode=$($v.LegacyDefaultPrinterMode) queues=$(@(Get-ChildItem $queues -Name | Sort-Object) -join '+') kept=$r" }
function Default-Rows([DateTime]$since) { (@(Host-Rows $since 242) | ForEach-Object { $_.values.stage }) -join ' ' }
# One connection of some seconds, with everything that was written meanwhile and after it.
function Over-Connection([string]$name) {
  App-Step "default-$name" {
    $at = Get-Date; $job = Start-Job -ArgumentList $mine, $queues, $record -ScriptBlock {
      param($mine, $queues, $record) function Written { $v = Get-ItemProperty $mine; $r = try { & { $s = [IO.File]::Open($record, 'Open', 'Read', 'ReadWrite,Delete'); try { ((New-Object IO.StreamReader $s).ReadToEnd() | ConvertFrom-Json).previous } finally { $s.Dispose() } } } catch { '-' }; "default=$("$($v.Device)".Split(',')[0]) mode=$($v.LegacyDefaultPrinterMode) queues=$(@(Get-ChildItem $queues -Name | Sort-Object) -join '+') kept=$r" }
      $last = ''; while ($true) { $now = Written; if ($now -ne $last) { "$([DateTime]::Now.ToString('mm:ss.fff')) $now"; $last = $now }; Start-Sleep -Milliseconds 10 }
    }
    Start-Sleep 2; $null = Open-Desktop; Start-Sleep 5; Close-Desktop; Start-Sleep 5; Stop-Job $job; $said = @(Receive-Job $job); Remove-Job $job -Force
    $said | ForEach-Object { Write-Host "       $_" }; [ordered]@{ rows = Default-Rows $at; after = Written }
  }
}
# The Host goes while the stream runs, ended in order (an update) or not (a crash), and some program asks for the default all the time.
function Over-Host-End([string]$name, [scriptblock]$end) {
  App-Step "default-$name" {
    $before = [Probe.Printers]::Default(); $null = Open-Desktop; $null = Wait-For 'the Multitap printer as the default' 30 { Ours | Where-Object { (Get-ItemProperty $mine).Device -like "$_,*" } }
    $at = Get-Date; $said = [ordered]@{}; & $end $said
    $asked = New-Object System.Collections.Generic.List[string]; $back = $false
    while (((Get-Date) - $at).TotalSeconds -lt 60) { $now = [Probe.Printers]::Default(); if (-not $asked.Count -or $asked[$asked.Count - 1] -ne $now) { $asked.Add($now) }; if (-not $back -and $now -eq $before) { $said.defaultMs = [int]((Get-Date) - $at).TotalMilliseconds; $back = $true }; if ($back -and (Get-Service MultitapHost).Status -eq 'Running') { break }; Start-Sleep -Milliseconds 20 }
    $said.asked = $asked -join ' > '; $said.after = Written; $said.rows = Default-Rows $at
    if (-not $back) { throw "the default was ${before}: $($said | ConvertTo-Json -Compress)" }
    if ((Get-Service MultitapHost).Status -ne 'Running') { Start-Service MultitapHost }
    $null = Wait-For 'the stream again' 90 { (Host-Rows $at 200 | Where-Object { $_.values.stage -eq 10 }) -and ((Server-State).sessions | Where-Object { $_.attached -and $_.ready }) }; Start-Sleep 5
    Close-Desktop; $null = Wait-For 'the end of the printer' 20 { -not (Ours) }; Start-Sleep 1; $said.end = [Probe.Printers]::Default(); if ($said.end -ne $before) { throw "the default was $before and ended as $($said.end): $($said | ConvertTo-Json -Compress)" }; $said
  }
}
App-Step 'defaultFresh' { Written } -Needed
Over-Connection 'first'
Over-Connection 'second'
App-Step 'defaultAsked' { $api = [Probe.Printers]::Default(); $written = Written; Start-Sleep 2; "asked: $api; then $written; later $(Written)" }
Over-Connection 'afterAsking'
App-Step 'defaultSeen' { $wmi = "$((Get-CimInstance Win32_Printer -Filter 'Default=TRUE').Name)"; "Windows' list says: $wmi; then $(Written); asked: $([Probe.Printers]::Default())" }
Over-Connection 'afterSeeing'
App-Step 'defaultChosen' { $set = [Probe.Printers]::Choose('Microsoft Print to PDF'); "chosen: $set; $(Written)" }
Over-Connection 'chosen'
Over-Connection 'chosenAgain'
Over-Connection 'chosenThird'
# "Let Windows manage my default printer" switched off.
App-Step 'defaultFixed' { Set-ItemProperty $mine LegacyDefaultPrinterMode 1 -Type DWord; "chosen: $([Probe.Printers]::Choose('Microsoft Print to PDF')); $(Written)" }
Over-Connection 'fixed'
Over-Connection 'fixedAgain'
Over-Host-End 'hostStopped' { param($said) Stop-Service MultitapHost -Force; $said.stoppedMs = [int]((Get-Date) - $at).TotalMilliseconds; $said.stopped = Written; if (Ours) { throw "our printer stayed: $($said.stopped)" }; $now = [Probe.Printers]::Default(); if ($now -ne $before) { throw "the default was $before and is $now with the Host gone" }; Start-Service MultitapHost }
Over-Host-End 'hostEnded' { param($said) $id = (Get-CimInstance Win32_Service -Filter "Name='MultitapHost'").ProcessId; Stop-Process -Id $id -Force }
