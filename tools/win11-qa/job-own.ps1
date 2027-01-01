# minutes: 170
# modern standby
# Windows' own lock, nothing set by hand: a PC with modern standby gets DelayLockInterval 900 from Windows itself ("sign in again 15 minutes after the screen went off").
# The Host keeps it awake, its only display is the Host's own. Without the switch "Don't lock automatically" it has to lock; with it not, in three times that
# long; switched off again it has to lock again; and removing the Host with the switch on puts Windows' own value back.
. "$here\keep.ps1"; Say "a fresh Windows, before the Host: DelayLockInterval $(Read-Value $desk DelayLockInterval)"; Say-Keep 'all of it:' (Get-Keep -Explicit)
Install-TheHost -Only; if (-not (Use-TrialHost)) { Say 'this job needs the unreleased Host'; return 1 }
Start-Audit; Say "keep awake: $(Ask-Host @{ action = 'setKeepAwake'; enabled = $true })"; & powercfg.exe /change monitor-timeout-ac 1; & powercfg.exe /change monitor-timeout-dc 1; Save-Keep start (Get-Keep); Say-Power; $since = Get-Date
Check ((Read-Value $desk DelayLockInterval) -eq 'DWord 900') 'Windows itself asks for a sign-in 900 s after the display went off'
# Before that lock the clock lies over the desktop already. What takes it away then: a move of the mouse, a key?
Press 'shift'; Look 'before' 'w80,win,g,d,move,w6,win,g,d,ctrl,w6,win,g,d'; Press 'shift'; Look 'before-key' 'w80,g,ctrl,w6,win,g,d'; Press 'shift'
Look 'without' 'u1300,w20,win,g,d,move,w6,win,g,d,ctrl,w6,win,g,d,ctrl,w5,space,w6'; $log = Get-Content C:\out\without-steps.log
$dark = @($log -match '\* display = 0 \(unlocked\)')[0]; $lock = @($log -match '^\S+ +LOCKED after ')[0]; $took = 0
if ($dark -and $lock) { $took = [int]([datetime]$lock.Substring(0, 12) - [datetime]$dark.Substring(0, 12)).TotalSeconds; if ($took -lt 0) { $took += 86400 } }
Check ($took -gt 0) "without the switch Windows locks by itself: $took s after the display went off"; Wake-Desk; Check-Same start 'waiting and locking changed nothing'
Set-Switch $true 'on'; Say-Keep 'with the switch on:' (Get-Keep -Explicit); $for = [Math]::Max(2700, 3 * $took) + 90; Press 'shift'
Look 'with' "u$for,win,g,d,move,w4,g,d" -minutes 75; Check (-not (Get-Locked) -and -not @((Get-Content C:\out\with-steps.log) -cmatch ' LOCKED').Count) "with the switch Windows does not lock in $for s"; Wake-Desk
Set-Switch $false 'off'; Check-Same start "switched off, every value is Windows' own again"; Press 'shift'; $again = Wait-Lock 'again' 1300; Check ($again -gt 0) "switched off, Windows locks by itself again: after $again s with the display on for the first minute"; Wake-Desk
Set-Switch $true 'on'; Start-Sleep 20; Get-PnpDevice -Class Display | Where-Object { $_.InstanceId -notlike 'ROOT\DISPLAY\*' } | Enable-PnpDevice -Confirm:$false -ErrorAction SilentlyContinue; Start-Sleep 5
$entry = @(Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\*' | Where-Object DisplayName -like 'Multitap*Host*'); Say "removing $($entry.DisplayName -join ', ')"
$gone = Start-Process msiexec.exe -ArgumentList '/x', $entry[0].PSChildName, '/qn', '/norestart', '/l*v', 'C:\out\removal.log' -PassThru; if (-not $gone.WaitForExit(600000)) { $gone.Kill() }; Check ($gone.ExitCode -in 0, 3010 -and -not (Get-Service MultitapHost -ErrorAction SilentlyContinue)) "the Host is removed (exit $($gone.ExitCode))"
Check-Same start "removed with the switch on, every value is Windows' own again"; Say "the Host's own files after the removal: [$(Read-Choice)]"; Say-Rows 'own'; Say-Events $since
$failed = @(Get-Content C:\out\failed.txt -ErrorAction SilentlyContinue); Say "$(if ($failed.Count) { "$($failed.Count) FAILED:`n  $($failed -join "`n  ")" } else { 'every check passed' })"; [int]($failed.Count -gt 0)
