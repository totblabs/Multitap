# minutes: 330
# modern standby
# The two PCs in question: modern standby, kept awake by the Host, their only display the Host's own, no password, and "sign in again" every time. Windows locks by itself when the
# display goes off. What has the input and what is in front then, after a quarter of an hour and after three hours, and what takes it away?
$desk = 'HKCU:\Control Panel\Desktop'; Install-TheHost -Only; Start-Audit; Say "keep awake: $(Ask-Host @{ action = 'setKeepAwake'; enabled = $true })"; & powercfg.exe /change monitor-timeout-ac 1
Say "DelayLockInterval was [$((Get-ItemProperty $desk).DelayLockInterval)], 0 now"; New-ItemProperty $desk DelayLockInterval -Value 0 -PropertyType DWord -Force | Out-Null; Say-Power; $since = Get-Date
$next = { if (Get-Locked) { Open-Lock }; Press 'shift'; Start-Sleep 2 }; . $next
Look 'quarter' 'u600,w20,win,w900,win,g,d,ctrl,w6,win,g,d,ctrl,w6,g,d,space,w8'; . $next
Look 'hours' 'u600,w11000,win,g,d,ctrl,w8,win,g,d,ctrl,w6,g,d,space,w8' -minutes 260; . $next
Say-Events $since; 0
