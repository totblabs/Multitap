# Shared by the jobs about "Don't lock automatically" (keep-unlocked-v1, apps/windows_host/src/keep_unlocked.hpp): the values of Windows it may change, read and
# compared, the switch itself as Host settings presses it, its rows, and waiting for a lock that Windows makes by itself.
$desk = 'HKCU:\Control Panel\Desktop'; $lockId = '0e796bdb-100d-47d6-a2d5-f7d2daa51f51'; $none = 'fea3413e-7e05-4911-9a71-700331f1c294'
function Read-Value([string]$path, [string]$name) { $key = Get-Item -LiteralPath $path -ErrorAction SilentlyContinue; if ($null -eq $key) { return 'absent' }; $value = $key.GetValue($name, $null); if ($null -eq $value) { 'absent' } else { "$($key.GetValueKind($name)) $value" } }
# Every value the switch may change, and those beside them that decide the lock, with their types. "explicit": whether the plan has a value of its own in
# the registry or Windows' default counts: told, not compared, as Windows' power functions cannot take one away again.
function Get-Keep([switch]$Explicit) {
  $all = [ordered]@{}; foreach ($name in 'DelayLockInterval', 'ScreenSaverIsSecure', 'ScreenSaveActive', 'SCRNSAVE.EXE', 'ScreenSaveTimeOut') { $all["user $name"] = Read-Value $desk $name }
  $all['plan in use'] = [regex]::Match((powercfg /getactivescheme), '[0-9a-f-]{36}').Value
  foreach ($plan in [regex]::Matches((powercfg /l) -join "`n", '[0-9a-f]{8}-[0-9a-f-]{27}').Value) {
    foreach ($m in [regex]::Matches((powercfg /qh $plan SUB_NONE CONSOLELOCK) -join "`n", 'Current (AC|DC) Power Setting Index: (0x[0-9a-f]+)')) { $all["plan $plan sign in on waking $($m.Groups[1].Value)"] = $m.Groups[2].Value }
    if ($Explicit) { foreach ($kind in 'ACSettingIndex', 'DCSettingIndex') { $all["explicit $plan $kind"] = Read-Value "HKLM:\SYSTEM\CurrentControlSet\Control\Power\User\PowerSchemes\$plan\$none\$lockId" $kind } } }
  $all['policy InactivityTimeoutSecs'] = Read-Value 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\System' 'InactivityTimeoutSecs'
  $all['policy of a device management'] = Read-Value 'HKLM:\SYSTEM\CurrentControlSet\Control\EAS\Policies' '7'
  foreach ($kind in 'ACSettingIndex', 'DCSettingIndex') { $all["policy sign in on waking $kind"] = Read-Value "HKLM:\SOFTWARE\Policies\Microsoft\Power\PowerSettings\$lockId" $kind }
  $all['policy screen saver'] = Read-Value 'HKCU:\Software\Policies\Microsoft\Windows\Control Panel\Desktop' 'ScreenSaverIsSecure'; $all }
function Say-Keep([string]$title, $all) { Say "$title`n$(($all.Keys | ForEach-Object { "  $_ = $($all[$_])" }) -join "`n")" }
function Save-Keep([string]$name, $all) { $all | ConvertTo-Json | Set-Content "C:\out\keep-$name.json" -Encoding utf8 }
# A failure is kept over the restart of this Windows.
function Check([bool]$good, [string]$what) { if ($good) { Say "ok      $what" } else { Say "FAILED  $what"; Add-Content C:\out\failed.txt $what } }
function Check-Same([string]$name, [string]$what) {
  $was = Get-Content "C:\out\keep-$name.json" -Raw | ConvertFrom-Json; $now = Get-Keep; $other = @($was.PSObject.Properties | Where-Object { "$($now[$_.Name])" -ne "$($_.Value)" } | ForEach-Object { "$($_.Name): was [$($_.Value)], is [$($now[$_.Name])]" }) + @($now.Keys | Where-Object { $was.PSObject.Properties.Name -notcontains $_ } | ForEach-Object { "$_ is new" })
  Check (-not $other.Count) "$what$(if ($other.Count) { ': ' + ($other -join '; ') })" }
function Set-Switch([bool]$on, [string]$state) { $answer = Ask-Host @{ action = 'setKeepUnlocked'; enabled = $on }; $got = ($answer | ConvertFrom-Json).keepUnlocked; Check ($got.enabled -eq $on -and $got.serviceTold -eq $true -and $got.state -eq $state) "the switch $(if ($on) { 'on' } else { 'off' }): $answer" }
function Read-Choice { @(Get-ChildItem C:\ProgramData\Multitap\Host\private -Filter 'keep-unlocked*.json' -ErrorAction SilentlyContinue | ForEach-Object { "$($_.Name) $(Get-Content -LiteralPath $_.FullName -Raw)" }) -join '; ' }
# How long after the sign-in of this start the Host had the values in place: its rows of hostAction 312 beside Windows' own word of the sign-in.
function Say-SignIn {
  $in = Get-WinEvent -FilterHashtable @{ LogName = 'Microsoft-Windows-TerminalServices-LocalSessionManager/Operational'; Id = 21 } -MaxEvents 1 -ErrorAction SilentlyContinue; $start = (Get-CimInstance Win32_OperatingSystem).LastBootUpTime
  Say "started $($start.ToUniversalTime().ToString('HH:mm:ss.fff')), signed in $($in.TimeCreated.ToUniversalTime().ToString('HH:mm:ss.fff'))"
  Get-Content C:\ProgramData\Multitap\Host\events.jsonl -Tail 400 -ErrorAction SilentlyContinue | Where-Object { $_ -match '"action":312\b' } | Select-Object -Last 6 | ForEach-Object { Say "  $_" } }
function Say-Rows([string]$title) { $rows = @('events.previous.jsonl', 'events.jsonl' | ForEach-Object { Get-Content "C:\ProgramData\Multitap\Host\$_" -ErrorAction SilentlyContinue } | Where-Object { $_ -match '"action":312\b' }); $rows | Set-Content "C:\out\rows-$title.txt"; Say "the Host's rows ($title): $($rows.Count)`n$($rows -join "`n")" }
# Nobody touches anything until Windows locks, at most so long. Seconds until the lock; 0: it did not lock.
function Wait-Lock([string]$tag, [int]$seconds) { $from = Get-Date; Look $tag "u$seconds" -minutes ([int]($seconds / 60) + 10); $took = [int]((Get-Date) - $from).TotalSeconds; if (Get-Locked) { Say "$tag`: locked within $took s"; $took } else { Say "$tag`: not locked in $took s"; 0 } }
function Wake-Desk { if (Get-Locked) { Open-Lock } else { Press 'ctrl'; Start-Sleep 2; Press 'ctrl' }; Start-Sleep 5 }  # not Shift: five of them in a row ask about sticky keys
