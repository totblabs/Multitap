# minutes: 240
# "Don't lock automatically" (keep-unlocked-v1, apps/windows_host/src/keep_unlocked.hpp) on a real Windows 11, as on a PC nobody sits at: an account
# without a password that signed in by itself, the Host keeps the system awake, the only display is the Host's own, and that goes off after a minute.
# Without the switch: does it lock, how long after, and after a sleep? With it: the same waits. Off again, and after removing the Host: every value as at the start.
# Needs the run's unreleased Host (host.zip) with MultitapHost.exe AND MultitapHostTool.exe of the branch: the second one puts things back while the Host is removed.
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
function Say-Rows([string]$title) { $rows = @('events.previous.jsonl', 'events.jsonl' | ForEach-Object { Get-Content "C:\ProgramData\Multitap\Host\$_" -ErrorAction SilentlyContinue } | Where-Object { $_ -match '"action":312\b' }); $rows | Set-Content "C:\out\rows-$title.txt"; Say "the Host's rows ($title): $($rows.Count)`n$($rows -join "`n")" }
# Nobody touches anything until Windows locks, at most so long. Seconds until the lock; 0: it did not lock.
function Wait-Lock([string]$tag, [int]$seconds) { $from = Get-Date; Look $tag "u$seconds" -minutes ([int]($seconds / 60) + 10); $took = [int]((Get-Date) - $from).TotalSeconds; if (Get-Locked) { Say "$tag`: locked within $took s"; $took } else { Say "$tag`: not locked in $took s"; 0 } }
# To sleep and woken by the machine a minute later. $null where it did not sleep at all; otherwise whether Windows is locked after it.
function Test-Sleep([string]$tag) {
  if ((((powercfg /a) -join "`n") -split 'not available')[0] -notmatch 'S3') { Say "$tag`: this machine cannot sleep"; return $null }
  $from = Get-Date; Add-Type -AssemblyName System.Windows.Forms; Press '!wake@60'; Start-Sleep 2; $asked = [Windows.Forms.Application]::SetSuspendState('Suspend', $false, $false); Start-Sleep 90
  $slept = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; ProviderName = 'Microsoft-Windows-Kernel-Power'; Id = 42; StartTime = $from } -ErrorAction SilentlyContinue).Count; $locked = Get-Locked
  Say "$tag`: asked $asked, slept $slept time(s), Windows is $(if ($locked) { 'locked' } else { 'not locked' }) afterwards"; if ($slept) { $locked } else { $null } }
function Wake-Desk { if (Get-Locked) { Open-Lock } else { Press 'shift' }; Start-Sleep 5 }

if (-not $Phase) {
  $fresh = Get-Keep -Explicit; Say-Keep 'a fresh Windows, before the Host:' $fresh; Say "sleep: $((powercfg /a) -join ' ' -replace '\s+', ' ')"
  Install-TheHost -Only; if (-not (Use-TrialHost)) { Say 'this job needs the unreleased Host'; return 1 }
  if (-not (Test-Path C:\work\trial\MultitapHostTool.exe) -and -not (Get-ChildItem C:\work\trial -Recurse -Filter MultitapHostTool.exe)) { Say 'host.zip has no MultitapHostTool.exe: removing the Host would be the released one and put nothing back'; return 1 }
  Start-Audit; Say "keep awake: $(Ask-Host @{ action = 'setKeepAwake'; enabled = $true })"; & powercfg.exe /change monitor-timeout-ac 1; & powercfg.exe /change monitor-timeout-dc 1
  $status = (Ask-Host @{ action = 'status' }) | ConvertFrom-Json; $status = if ($status.status) { $status.status } else { $status }; Check ($status.keepUnlocked.enabled -eq $false -and $status.keepUnlocked.state -eq 'off') "off as installed: $($status.keepUnlocked | ConvertTo-Json -Compress)"
  Save-Keep start (Get-Keep); Say-Power; $since = Get-Date
  # (a) As Windows is.
  $took = Wait-Lock 'without' 1500; Check ($took -gt 0) "without the switch Windows locks by itself ($took s after the last input; if it does not, this run shows nothing about the display)"; Wake-Desk
  $asleep = Test-Sleep 'without-sleep'; if ($null -ne $asleep) { Check $asleep 'without the switch Windows is locked after a sleep' }; Wake-Desk; Check-Same start 'waiting, locking and sleeping changed nothing'
  # (b) With it.
  Set-Switch $true 'on'; Say-Keep 'with the switch on:' (Get-Keep -Explicit); $for = [Math]::Max(1200, 3 * $took); Press 'shift'
  Check ((Wait-Lock 'with' $for) -eq 0) "with the switch Windows does not lock in $for s, the display off"; Wake-Desk
  $asleep = Test-Sleep 'with-sleep'; if ($null -ne $asleep) { Check (-not $asleep) 'with the switch Windows is not locked after a sleep' }; Wake-Desk
  # A person still locks it, and it stays locked until a person opens it.
  [void][Probe.Lock]::LockWorkStation(); Start-Sleep 30; Check (Get-Locked) 'a lock somebody asks for still locks, and nothing opens it'; Wake-Desk
  # (c) Off.
  Set-Switch $false 'off'; Check-Same start 'switched off, every value is as at the start'
  # Changed in Windows while it is on: taken again within a minute, and theirs is what comes back.
  Set-Switch $true 'on'; New-ItemProperty $desk DelayLockInterval -Value 60 -PropertyType DWord -Force | Out-Null; foreach ($kind in '/setacvalueindex', '/setdcvalueindex') { & powercfg.exe $kind SCHEME_CURRENT SUB_NONE CONSOLELOCK 1 }; & powercfg.exe /setactive SCHEME_CURRENT; $mine = Get-Keep; Save-Keep mine $mine; Start-Sleep 130
  Say-Keep 'two minutes after a change in Windows, the switch still on:' (Get-Keep); Check ((Read-Value $desk DelayLockInterval) -match ' (-1|4294967295)$') 'a value changed in Windows was taken again while the switch is on'
  Set-Switch $false 'off'; Check-Same mine 'switched off, what was changed in Windows meanwhile is there'
  $first = Get-Content C:\out\keep-start.json -Raw | ConvertFrom-Json; if ($first.'user DelayLockInterval' -eq 'absent') { Remove-ItemProperty $desk DelayLockInterval } else { Set-ItemProperty $desk DelayLockInterval ([int]($first.'user DelayLockInterval' -split ' ')[1]) }
  foreach ($kind in 'AC', 'DC') { & powercfg.exe "/set$($kind.ToLower())valueindex" SCHEME_CURRENT SUB_NONE CONSOLELOCK ([Convert]::ToInt32($first."plan $($first.'plan in use') sign in on waking $kind", 16)) }; & powercfg.exe /setactive SCHEME_CURRENT; Check-Same start 'the start made again for the rest'
  # A screen saver that asks for a sign-in, and a restart with the switch on.
  Set-ItemProperty $desk ScreenSaverIsSecure '1' -Type String; Save-Keep secure (Get-Keep); Set-Switch $true 'on'; Check ((Read-Value $desk ScreenSaverIsSecure) -eq 'String 0') 'a screen saver does not ask for a sign-in any more'
  Say-Rows 'first'; Say-Events $since; Again 'restarted'
}
$since = Get-Date; Start-Audit; Start-Sleep 30; $status = (Ask-Host @{ action = 'status' }) | ConvertFrom-Json; $status = if ($status.status) { $status.status } else { $status }
Check ($status.keepUnlocked.enabled -eq $true -and $status.keepUnlocked.state -eq 'on') "on after a restart of Windows: $($status.keepUnlocked | ConvertTo-Json -Compress)"; Press 'shift'
Check ((Wait-Lock 'restarted' 1200) -eq 0) 'after a restart Windows does not lock in 1200 s, the display off'; Wake-Desk; Say-Rows 'restarted'
# (d) Removed with the switch on, as "Uninstall" in Windows' settings does it.
$entry = @(Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\*' | Where-Object DisplayName -like 'Multitap*Host*'); Say "removing $($entry.DisplayName -join ', ')"
$gone = Start-Process msiexec.exe -ArgumentList '/x', $entry[0].PSChildName, '/qn', '/norestart', '/l*v', 'C:\out\removal.log' -PassThru; if (-not $gone.WaitForExit(600000)) { $gone.Kill() }; Check ($gone.ExitCode -in 0, 3010 -and -not (Get-Service MultitapHost -ErrorAction SilentlyContinue)) "the Host is removed (exit $($gone.ExitCode))"
Check-Same secure 'removed with the switch on, every value is as it was before the switch'; Say-Keep 'after removing the Host:' (Get-Keep -Explicit); Say-Rows 'removed'; Say-Events $since
$failed = @(Get-Content C:\out\failed.txt -ErrorAction SilentlyContinue); Say "$(if ($failed.Count) { "$($failed.Count) FAILED:`n  $($failed -join "`n  ")" } else { 'every check passed' })"; [int]($failed.Count -gt 0)
