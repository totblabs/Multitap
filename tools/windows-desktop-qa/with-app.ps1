# The Windows app and the Host together (run.ps1 -App): the app of one release shows the desktop it runs on, through the
# real Host. The picture holds itself, so the test does not look for a colour on the screen: it reads what the app and
# the Host wrote down about the connection, and keeps a picture of the screen for each step. The mouse rests on the
# small test picture: a movement over the desktop's window would come back through the Host and move on by itself.
$events = Join-Path $env:ProgramData 'Multitap\Host\events.jsonl'
# The Host's own rows since a moment, for one action.
function Host-Rows([DateTime]$since, [int]$action) {
  $from = $since.ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ss.fffZ'); $stream = [IO.File]::Open($events, 'Open', 'Read', 'ReadWrite,Delete')
  try { $lines = (New-Object IO.StreamReader $stream).ReadToEnd() -split "`n" } finally { $stream.Dispose() }
  $lines | Where-Object { $_ -match "`"action`":$action[,}]" } | ForEach-Object { $_ | ConvertFrom-Json } | Where-Object { [string]::CompareOrdinal($_.time, $from) -ge 0 }
}
function Server-State { Invoke-RestMethod "$control/state" }
# What the app reported about its picture since a moment (a row for every half minute or so).
function App-Rows([DateTime]$since) { $from = $since.ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ss.fffZ'); Invoke-RestMethod "$control/events" | ForEach-Object { $_ } | Where-Object { $_.event -eq 'streamStats' -and [string]::CompareOrdinal($_.time, $from) -ge 0 } }
function Rest-Mouse { [void][Probe.Mouse]::SetCursorPos(4, 4) }
# As a click on the maximize button: the whole screen. A smaller window would shrink for ever, because the desktop takes
# the window's size and Windows keeps the window inside the desktop. The app takes the click once the picture is there.
function Fill-Screen { $null = Wait-For 'the whole screen' 15 { $w = Session-Window; if ($w) { if ([ProbeView]::FullScreen($w)) { 'full' } else { [void][ProbeView]::PostMessage($w, 0x112, [IntPtr]0xF030, [IntPtr]::Zero); Start-Sleep -Milliseconds 400 } } } }
# The picture as the app saw it over half a minute.
function Measure-Picture([DateTime]$since, [int]$seconds) {
  $row = Wait-For 'what the app says about its picture' $seconds { App-Rows $since | Where-Object { $_.values.windowMs -ge 20000 -and [string]::CompareOrdinal($_.time, $since.ToUniversalTime().AddMilliseconds($_.values.windowMs).ToString('yyyy-MM-ddTHH:mm:ss.fffZ')) -ge 0 } | Select-Object -Last 1 }
  $v = $row.values; $short = [ordered]@{}; foreach ($n in 'windowMs', 'width', 'height', 'decodeFps10', 'textureFps10', 'captureFps10', 'receiveKbps', 'targetKbps', 'rttMs', 'rttMaxMs', 'videoGapMaxMs', 'hostWorkUs', 'encodeUs', 'decodeUs', 'publishDelayUs', 'udpProbe', 'udpRttP50Ms', 'udpLossPct', 'udpActivePath', 'udpFallbacks', 'udpGaps', 'udpKeyRequests', 'losslessTiles', 'appCpuPct10', 'systemCpuPct10') { if ($null -ne $v.$n) { $short[$n] = $v.$n } }
  $short
}
# At least 10 new pictures a second, on UDP.
function Good-Picture([DateTime]$since, [int]$seconds) {
  $v = Measure-Picture $since $seconds; $said = $v | ConvertTo-Json -Compress
  if ($v.decodeFps10 -lt 100) { throw "too few pictures: $said" }; if ($v.udpActivePath -ne 1) { throw "not on UDP: $said" }; $v
}
# The same over a bad line, with a picture that needs real data. The connection must stay the one it was.
function Over-Line([string]$name, [int]$fps) {
  $id = (Server-State).sessions[0].id; $null = Invoke-RestMethod -Method Post "$control/line/$name"; Start-Sleep 5; $at = Get-Date
  $v = Measure-Picture $at 100; $line = Invoke-RestMethod "$control/line"; $v.line = "down $($line.down.passed) passed, $($line.down.lost) lost, $($line.down.full) over the queue; up $($line.up.passed), $($line.up.lost), $($line.up.full)"
  $rows = @(Host-Rows $at 271); $v.pathRows = @($rows | ForEach-Object { "$($_.values.stage)/$($_.values.error)" }) -join ' '; $said = $v | ConvertTo-Json -Compress
  if (-not ((Server-State).sessions | Where-Object { $_.attached -and $_.ready -and $_.id -eq $id })) { throw "the connection is not the one it was: $said" }; if ($v.decodeFps10 -lt $fps * 10) { throw "fewer than $fps pictures a second: $said" }; $v
}
function Open-Desktop {
  $null = Click-Words $apps '^Stream$' 30; $null = Wait-For 'the question' 15 { Find-Words $apps '^Connect to Probe desktop' }; $null = Click-Words $apps '^Connect$' 10; $script:asked = Get-Date; Rest-Mouse
  $null = Wait-For 'the stream' 30 { (Server-State).sessions | Where-Object { $_.attached -and $_.ready } }; $ready = [int]((Get-Date) - $asked).TotalMilliseconds; Fill-Screen
  $udp = Wait-For 'video on UDP' 15 { Host-Rows $asked 271 | Where-Object { $_.values.stage -eq 1 } | Select-Object -First 1 }
  [ordered]@{ readyMs = $ready; udpMs = [int]([DateTime]::Parse($udp.time).ToUniversalTime() - $asked.ToUniversalTime()).TotalMilliseconds; start = (Host-Rows $asked 200 | Where-Object { $_.values.stage -eq 10 } | Select-Object -Last 1).values }
}

$room = [ProbeView]::LargestScreen(); Start-Sleep 2; Write-Host "       the screen: $room"
# On a small screen the Host's settings would lie over the app's setup and take its clicks.
foreach ($p in Get-Process MultitapHostSettings -ErrorAction SilentlyContinue) { foreach ($w in [ProbeView]::Windows($p.Id)) { [void][ProbeView]::ShowWindow($w.Key, 6) } }; Clear-View
App-Step 'appInstall' { Run-Setup $appInstaller } -Needed
First-Use
App-Step 'appConnect' { Open-Desktop } -Needed
App-Step 'appPicture' { Good-Picture (Get-Date) 150 }
App-Step 'appCut' {
  $id = (Server-State).sessions[0].id; $at = Get-Date; $null = Invoke-RestMethod -Method Post "$control/cut"; $null = Wait-For 'the app again' 15 { $s = (Server-State).sessions | Where-Object { $_.attached -and $_.ready }; if ($s -and $s.id -eq $id) { $s } }; [int]((Get-Date) - $at).TotalMilliseconds
}
App-Step 'appCutHost' {
  $id = (Server-State).sessions[0].id; $at = Get-Date; $null = Invoke-RestMethod -Method Post "$control/cut-host"; Start-Sleep -Milliseconds 200
  $null = Wait-For 'the Host again' 20 { $v = Server-State; $s = $v.sessions | Where-Object { $_.attached -and $_.ready }; if ($v.host.connected -and $s -and $s.id -eq $id) { $s } }; [int]((Get-Date) - $at).TotalMilliseconds
}
App-Step 'appAfterCuts' { Good-Picture (Get-Date) 150 }
Set-Content (Join-Path $Out 'busy') 'busy'
foreach ($way in 'clean', 'far', 'lossy', 'narrow', 'wireless', 'phone') { App-Step "line-$way" { Over-Line $way 15 } }
Remove-Item (Join-Path $Out 'busy'); $null = Invoke-RestMethod -Method Post "$control/line/clean"
App-Step 'appClose' {
  [void][ProbeView]::PostMessage((Session-Window), 0x10, [IntPtr]::Zero, [IntPtr]::Zero); Start-Sleep 1; Save-Screen 'app-close-question'; [Probe.Keys]::Press(13, 0)
  $null = Wait-For 'the end of the session' 15 { -not (Server-State).sessions }; $null = Wait-For 'the desktop list' 15 { Find-Words $apps '^Stream$' }; 'the desktop list is back'
}
App-Step 'appAgain' { Open-Desktop }
App-Step 'appEnd' { App-Ids | ForEach-Object { Stop-Process -Id $_ -Force }; $null = Wait-For 'the end of the session' 60 { -not ((Server-State).sessions | Where-Object attached) }; 'ended' }
