# minutes: 200
# modern standby
# "Don't lock automatically" (keep-unlocked-v1, apps/windows_host/src/keep_unlocked.hpp) on a real Windows 11, as on a PC nobody sits at: an account
# without a password that signed in by itself, the Host keeps the system awake, the only display is the Host's own, and that goes off after a minute.
# Without the switch: does it lock, how long after, and after a sleep? With it: the same waits. Off again, and after removing the Host: every value as at the start.
# Needs the run's unreleased Host (host.zip) with MultitapHost.exe AND MultitapHostTool.exe of the branch: the second one puts things back while the Host is removed.
. "$here\keep.ps1"
# To sleep and woken by the machine a minute later. $null where it did not sleep at all; otherwise whether Windows is locked after it.
function Test-Sleep([string]$tag) {
  if ((((powercfg /a) -join "`n") -split 'not available')[0] -notmatch 'S3') { Say "$tag`: this machine cannot sleep"; return $null }
  $from = Get-Date; Add-Type -AssemblyName System.Windows.Forms; Press '!wake@60'; Start-Sleep 2; $asked = [Windows.Forms.Application]::SetSuspendState('Suspend', $false, $false); Start-Sleep 90
  $slept = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; ProviderName = 'Microsoft-Windows-Kernel-Power'; Id = 42; StartTime = $from } -ErrorAction SilentlyContinue).Count; $locked = Get-Locked
  Say "$tag`: asked $asked, slept $slept time(s), Windows is $(if ($locked) { 'locked' } else { 'not locked' }) afterwards"; if ($slept) { $locked } else { $null } }
# Into modern standby and out of it again, woken by the machine's keyboard after eight minutes: the Host lets the system sleep meanwhile. $null where it did not go there.
function Test-Standby([string]$tag) {
  if ((((powercfg /a) -join "`n") -split 'not available')[0] -notmatch 'S0 Low Power Idle') { Say "$tag`: this machine has no modern standby"; return $null }
  $from = Get-Date; Say "$tag`: $(Ask-Host @{ action = 'setKeepAwake'; enabled = $false })"; Press 'shift'; Press 'shift@480'; Look $tag 'w520'
  $events = @(Get-WinEvent -FilterHashtable @{ LogName = 'System'; ProviderName = 'Microsoft-Windows-Kernel-Power'; Id = 506, 507; StartTime = $from } -ErrorAction SilentlyContinue | Sort-Object TimeCreated | ForEach-Object { "$($_.TimeCreated.ToString('HH:mm:ss')) $($_.Id) $(($_.Message -split "`n")[0..1] -join ' ')" }); $locked = Get-Locked
  Say "$tag`: modern standby $(@($events -match ' 506 ').Count) time(s), Windows is $(if ($locked) { 'locked' } else { 'not locked' }) afterwards`n$($events -join "`n")"; Say "$tag`: $(Ask-Host @{ action = 'setKeepAwake'; enabled = $true })"; if (@($events -match ' 506 ').Count) { $locked } else { $null } }

if (-not $Phase) {
  $fresh = Get-Keep -Explicit; Say-Keep 'a fresh Windows, before the Host:' $fresh; Say "sleep: $((powercfg /a) -join ' ' -replace '\s+', ' ')"
  Install-TheHost -Only; if (-not (Use-TrialHost)) { Say 'this job needs the unreleased Host'; return 1 }
  if (-not (Test-Path C:\work\trial\MultitapHostTool.exe) -and -not (Get-ChildItem C:\work\trial -Recurse -Filter MultitapHostTool.exe)) { Say 'host.zip has no MultitapHostTool.exe: removing the Host would be the released one and put nothing back'; return 1 }
  Start-Audit; Say "keep awake: $(Ask-Host @{ action = 'setKeepAwake'; enabled = $true })"; & powercfg.exe /change monitor-timeout-ac 1; & powercfg.exe /change monitor-timeout-dc 1
  $status = (Ask-Host @{ action = 'status' }) | ConvertFrom-Json; $status = if ($status.status) { $status.status } else { $status }; Check ($status.keepUnlocked.enabled -eq $false -and $status.keepUnlocked.state -eq 'off') "off as installed: $($status.keepUnlocked | ConvertTo-Json -Compress)"
  Save-Keep start (Get-Keep); Say-Power; $since = Get-Date
  # (a) As Windows is: the display off, and modern standby. Where neither locks it, "every time" is chosen by hand, as an owner does in Windows' settings.
  $how = 'as Windows itself made it'; $took = Wait-Lock 'without' 300; Wake-Desk
  $asleep = Test-Sleep 'without-sleep'; if ($null -ne $asleep) { Check $asleep 'without the switch Windows is locked after a sleep' }; Wake-Desk
  $asleep = Test-Standby 'without-standby'; if ($null -ne $asleep) { Say "without the switch Windows is $(if ($asleep) { 'locked' } else { 'NOT locked' }) after modern standby, $how" }; Wake-Desk; Check-Same start 'waiting, locking and sleeping changed nothing'
  if (-not $took) {
    $how = 'DelayLockInterval 0 by hand'; New-ItemProperty $desk DelayLockInterval -Value 0 -PropertyType DWord -Force | Out-Null; Save-Keep start (Get-Keep); Press 'shift'; $took = Wait-Lock 'without-by-hand' 420; Wake-Desk
    if ($null -ne $asleep -and -not $asleep) { $asleep = Test-Standby 'without-standby-by-hand'; Say "without the switch Windows is $(if ($asleep) { 'locked' } else { 'NOT locked' }) after modern standby, $how"; Wake-Desk } }
  Check ($took -gt 0) "without the switch Windows locks by itself when the display goes off: after $took s, $how"
  # (b) With it.
  Set-Switch $true 'on'; Say-Keep 'with the switch on:' (Get-Keep -Explicit); $for = [Math]::Max(900, 3 * $took); Press 'shift'
  Check ((Wait-Lock 'with' $for) -eq 0) "with the switch Windows does not lock in $for s, the display off"; Wake-Desk
  $asleep = Test-Sleep 'with-sleep'; if ($null -ne $asleep) { Check (-not $asleep) 'with the switch Windows is not locked after a sleep' }; Wake-Desk
  $asleep = Test-Standby 'with-standby'; if ($null -ne $asleep) { Check (-not $asleep) 'with the switch Windows is not locked after modern standby' }; Wake-Desk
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
  # The machine loses its power right after the switch went off: a reset nobody told Windows of.
  Register-Again cut; Set-Switch $true 'on'; Start-Sleep 90; Set-Switch $false 'off'; Press '!reset'; Start-Sleep 900
}
if ($Phase -eq 'cut') {
  $since = Get-Date; Start-Audit; Check-Same start 'power lost right after switching off, every value is as at the start'; Say "the Host's own files: $(Read-Choice)"
  # A screen saver that asks for a sign-in, and a restart with the switch on.
  Set-ItemProperty $desk ScreenSaverIsSecure '1' -Type String; Save-Keep secure (Get-Keep); Set-Switch $true 'on'; Check ((Read-Value $desk ScreenSaverIsSecure) -eq 'String 0') 'a screen saver does not ask for a sign-in any more'
  Say-Rows 'first'; Say-Events $since; Again 'restarted'
}
$since = Get-Date; Start-Audit; Start-Sleep 30; Say-SignIn; $status = (Ask-Host @{ action = 'status' }) | ConvertFrom-Json; $status = if ($status.status) { $status.status } else { $status }
Check ($status.keepUnlocked.enabled -eq $true -and $status.keepUnlocked.state -eq 'on') "on after a restart of Windows: $($status.keepUnlocked | ConvertTo-Json -Compress)"; Press 'shift'
Check ((Wait-Lock 'restarted' 900) -eq 0) 'after a restart Windows does not lock in 900 s, the display off'; Wake-Desk; Say-Rows 'restarted'
# (d) Removed with the switch on, as "Uninstall" in Windows' settings does it.
$entry = @(Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\*' | Where-Object DisplayName -like 'Multitap*Host*'); Say "removing $($entry.DisplayName -join ', ')"
$gone = Start-Process msiexec.exe -ArgumentList '/x', $entry[0].PSChildName, '/qn', '/norestart', '/l*v', 'C:\out\removal.log' -PassThru; if (-not $gone.WaitForExit(600000)) { $gone.Kill() }; Check ($gone.ExitCode -in 0, 3010 -and -not (Get-Service MultitapHost -ErrorAction SilentlyContinue)) "the Host is removed (exit $($gone.ExitCode))"
Check-Same secure 'removed with the switch on, every value is as it was before the switch'; Say "the Host's own files after the removal: [$(Read-Choice)]"; Say-Keep 'after removing the Host:' (Get-Keep -Explicit); Say-Rows 'removed'; Say-Events $since
$failed = @(Get-Content C:\out\failed.txt -ErrorAction SilentlyContinue); Say "$(if ($failed.Count) { "$($failed.Count) FAILED:`n  $($failed -join "`n  ")" } else { 'every check passed' })"; [int]($failed.Count -gt 0)
