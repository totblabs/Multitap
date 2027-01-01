# minutes: 330
# modern standby
# A PC like the two in question: modern standby, kept awake by the Host, its only display the Host's own. What a locked Windows is there at once, after minutes and after hours.
Install-TheHost -Only; Start-Audit; Say "keep awake: $(Ask-Host @{ action = 'setKeepAwake'; enabled = $true })"; Say-Power; $since = Get-Date; Start-Process notepad; Start-Sleep 4
$open = { if (Get-Locked) { Open-Lock }; Start-Sleep 5 }
Look 'desk' 'w3,g,d'
Look 'now' 'w8,win,g,d,ctrl,w5,win,g,d,ctrl,w5,space,w6' -Lock; . $open
Look 'off' 'w6,off,w60,win,g,d,ctrl,w5,win,g,d,ctrl,w5,g,d,space,w6' -Lock; . $open
Look 'alone' 'w1200,win,g,d,ctrl,w6,win,g,d,ctrl,w6,g,d,space,w6' -Lock; . $open
Say-Events $since; $since = Get-Date
Look 'hours' 'w12000,win,g,d,ctrl,w8,win,g,d,ctrl,w6,g,d,space,w6' -Lock -minutes 240; . $open
Say-Events $since; 0
