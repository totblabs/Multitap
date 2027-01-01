# minutes: 150
# What has the input and what is in front on a locked Windows 11: at once, with the display off, after minutes of it, and what takes the clock away.
Start-Audit; Say-Power; Say "lock app: $((Get-AppxPackage *LockApp* | ForEach-Object { "$($_.PackageFullName) $($_.Status)" }) -join '; ')"; $since = Get-Date; Start-Process notepad; Start-Sleep 4
$open = { if (Get-Locked) { Open-Lock }; Start-Sleep 5 }
Look 'ctrl' 'w8,win,g,d,ctrl,w5,win,g,d,ctrl,w5,space,w6' -Lock; . $open
Look 'space' 'w8,space,w6,g,d,space,w6,enter,w6' -Lock; . $open
Look 'mouse' 'w8,move,w5,click,w5,g,d,click,w5' -Lock; . $open
Look 'f24' 'w8,f24,w5,enter,w5,g,d,enter,w5' -Lock; . $open
Look 'off' 'w6,off,w40,win,g,d,ctrl,w5,win,g,d,ctrl,w5,g,d,space,w6' -Lock; . $open
Look 'minutes' 'w6,off,w900,win,g,d,ctrl,w6,win,g,d,ctrl,w5,space,w6' -Lock; . $open
# Left alone: Windows turns the display off by itself after a minute on the lock screen.
Look 'alone' 'w2400,win,g,d,move,w8,win,g,d,ctrl,w6,space,w6' -Lock; . $open
Say-Events $since; 0
