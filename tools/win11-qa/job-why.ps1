# minutes: 120
# modern standby
# What makes Windows 11 lock by itself when its display goes off? The value behind "If you've been away, when should Windows require you to sign in again?"
# (DelayLockInterval), one after another, with something that keeps the system awake, as the Host does; then without it, into modern standby.
$desk = 'HKCU:\Control Panel\Desktop'; Start-Audit; Start-System awake 'awake C:\out 28000 a-'; Start-Sleep 3; & powercfg.exe /change monitor-timeout-ac 1; Say-Power; $since = Get-Date
$next = { if (Get-Locked) { Open-Lock }; Press 'shift'; Start-Sleep 2 }
Look 'asis' 'u480'; . $next
New-ItemProperty $desk DelayLockInterval -Value 0 -PropertyType DWord -Force | Out-Null; Say 'DelayLockInterval 0'
Look 'zero' 'u300,w300,win,g,d,ctrl,w6,win,g,d,ctrl,w5,space,w6'; . $next
New-ItemProperty $desk DelayLockInterval -Value 120 -PropertyType DWord -Force | Out-Null; Say 'DelayLockInterval 120'
Look 'two-minutes' 'u420,w20,space,w6,space,w6'; . $next
New-ItemProperty $desk DelayLockInterval -Value ([uint32]4294967295) -PropertyType DWord -Force -ErrorAction SilentlyContinue | Out-Null; if ((Get-ItemProperty $desk).DelayLockInterval -ne -1) { & reg.exe add 'HKCU\Control Panel\Desktop' /v DelayLockInterval /t REG_DWORD /d 0xffffffff /f | Out-Null }; Say "DelayLockInterval $((Get-ItemProperty $desk).DelayLockInterval)"
Look 'never' 'u300'; . $next; Say-Events $since; $since = Get-Date
# Nothing keeps it awake now: the display goes off after one minute, sleep after five; the machine's keyboard wakes it after twelve.
Remove-ItemProperty $desk DelayLockInterval; Stop-ScheduledTask awake; Get-Process look -ErrorAction SilentlyContinue | Stop-Process -Force; Press 'shift'; Say-Power
Press 'shift@720'; Look 'asleep' 'w800,win,g,d'; Say "after modern standby Windows is $(if (Get-Locked) { 'locked' } else { 'not locked' })"; . $next
Say-Events $since; 0
