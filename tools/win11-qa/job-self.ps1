# minutes: 200
# modern standby
# When does Windows 11 lock by itself, as it is installed, with an account without a password, on a machine with modern standby? Something keeps the
# system awake all the time, as the Host does (no request for the display), and the display goes off after a minute.
Start-Audit; Start-System awake 'awake C:\out 28000 a-'; Start-Sleep 3; & powercfg.exe /change monitor-timeout-ac 1; Say-Power; $since = Get-Date
Look 'self' 'u5400,w20,win,g,d,w300,win,g,d,move,w6,g,d,ctrl,w6,g,d,space,w8' -minutes 110; Say-Events $since; if (Get-Locked) { Open-Lock }
# The same without anything that keeps it awake.
Stop-ScheduledTask awake; Get-Process look -ErrorAction SilentlyContinue | Stop-Process -Force; Press 'shift'; Start-Sleep 3; Say-Power; $since = Get-Date
Look 'alone' 'u2400,w60,win,g,d,move,w6,g,d,ctrl,w6,g,d,space,w8'; Say-Events $since; 0
