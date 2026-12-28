# The Windows app and the Host together (run.ps1 -App): the app of one release shows the desktop it runs on, through the
# real Host. The picture holds itself, so the test does not look for a colour on the screen: it reads what the app and
# the Host wrote down about the connection, and keeps a picture of the screen for each step. The mouse rests on the
# small test picture: a movement over the desktop's window would come back through the Host and move on by itself.
$events = Join-Path $env:ProgramData 'Multitap\Host\events.jsonl'
Add-Type -Namespace Probe -Name Holds -MemberDefinition '[DllImport("user32.dll")] public static extern uint GetGuiResources(IntPtr process, uint flags);'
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
  $v = $row.values; $short = [ordered]@{}; foreach ($n in 'windowMs', 'width', 'height', 'decodeFps10', 'textureFps10', 'captureFps10', 'receiveKbps', 'targetKbps', 'rttMs', 'rttMaxMs', 'videoGapMaxMs', 'hostWorkUs', 'encodeUs', 'decodeUs', 'publishDelayUs', 'udpProbe', 'udpRttP50Ms', 'udpLossPct', 'udpActivePath', 'udpFallbacks', 'udpGaps', 'udpKeyRequests', 'losslessTiles', 'appCpuPct10', 'systemCpuPct10', 'fpsTarget', 'displayHz', 'presentDepth', 'shownPictures', 'presentLostDepth', 'presentLostBacklog', 'presentLostStood', 'presentLostStale', 'presentReplaced', 'republishedFrames', 'backlogTakes', 'takeIntervals', 'takeIntervalUs', 'showReadings', 'showBehind', 'rasterFrames', 'rasterUs', 'rasterMaxUs', 'frameSpanUs', 'frameSpanMaxUs') { if ($null -ne $v.$n) { $short[$n] = $v.$n } }
  # Why the connection asked its rate (app 1.1.90 on): the monitor, the desktop's limit, what this PC learned.
  $ready = Invoke-RestMethod "$control/events" | ForEach-Object { $_ } | Where-Object { $_.event -eq 'streamReady' -and $null -ne $_.values.rateAsked } | Select-Object -Last 1
  if ($ready) { $short['rate'] = "asked $($ready.values.rateAsked), monitor $($ready.values.rateDisplay), desktop $($ready.values.rateCeiling), fixed $($ready.values.rateCap), learned $($ready.values.rateLearned)" }
  $short
}
# At least 10 new pictures a second, on UDP.
function Good-Picture([DateTime]$since, [int]$seconds) {
  $v = Measure-Picture $since $seconds; $said = $v | ConvertTo-Json -Compress
  if ($v.decodeFps10 -lt 100) { throw "too few pictures: $said" }; if ($v.udpActivePath -ne 1) { throw "not on UDP: $said" }
  # From app 1.1.90 the app counts the pictures it showed, and the server keeps the count.
  if ([version]((Get-Item $app).VersionInfo.ProductVersion -replace '\+.*') -ge [version]'1.1.90' -and -not ($v.shownPictures -gt 0)) { throw "no count of shown pictures: $said" }; $v
}
# The same over a bad line, with a picture that needs real data. The connection must stay the one it was.
function Over-Line([string]$name, [int]$fps) {
  $id = (Server-State).sessions[0].id; $null = Invoke-RestMethod -Method Post "$control/line/$name"; Start-Sleep 5; $at = Get-Date
  $v = Measure-Picture $at 100; $line = Invoke-RestMethod "$control/line"; $v.line = "down $($line.down.passed) passed, $($line.down.lost) lost, $($line.down.full) over the queue; up $($line.up.passed), $($line.up.lost), $($line.up.full)"
  $rows = @(Host-Rows $at 271); $v.pathRows = @($rows | ForEach-Object { "$($_.values.stage)/$($_.values.error)" }) -join ' '; $said = $v | ConvertTo-Json -Compress
  if (-not ((Server-State).sessions | Where-Object { $_.attached -and $_.ready -and $_.id -eq $id })) { throw "the connection is not the one it was: $said" }; if ($v.decodeFps10 -lt $fps * 10) { throw "fewer than $fps pictures a second: $said" }; $v
}
# The card's button. From app 1.1.87 on a desktop left in full screen opens in full screen and its button says so; this
# test fills the screen in every connection, so every one after the first is such a card.
$card = '^Stream$|^Streaming . full screen$'
function Open-Desktop {
  $null = Click-Words $apps $card 30; $null = Wait-For 'the question' 15 { Find-Words $apps '^Connect to Probe desktop' }; $null = Click-Words $apps '^Connect$' 10; $script:asked = Get-Date; Rest-Mouse
  $null = Wait-For 'the stream' 30 { (Server-State).sessions | Where-Object { $_.attached -and $_.ready } }; $ready = [int]((Get-Date) - $asked).TotalMilliseconds; $full = [bool][ProbeView]::FullScreen((Session-Window)); Fill-Screen
  $udp = Wait-For 'video on UDP' 15 { Host-Rows $asked 271 | Where-Object { $_.values.stage -eq 1 } | Select-Object -First 1 }
  [ordered]@{ readyMs = $ready; openedFull = $full; udpMs = [int]([DateTime]::Parse($udp.time).ToUniversalTime() - $asked.ToUniversalTime()).TotalMilliseconds; start = (Host-Rows $asked 200 | Where-Object { $_.values.stage -eq 10 } | Select-Object -Last 1).values }
}

# Everything the app's windows say.
function App-Words {
  $ids = App-Ids
  foreach ($window in [Windows.Automation.AutomationElement]::RootElement.FindAll([Windows.Automation.TreeScope]::Children, [Windows.Automation.Condition]::TrueCondition)) {
    if ($ids -contains $window.Current.ProcessId) { $window.FindAll([Windows.Automation.TreeScope]::Descendants, [Windows.Automation.Condition]::TrueCondition) | ForEach-Object { $_.Current.Name -replace '\s+', ' ' } | Where-Object { $_ } | Select-Object -Unique }
  }
}
$room = [ProbeView]::LargestScreen(); Start-Sleep 2; Write-Host "       the screen: $room"
# On a small screen the Host's settings would lie over the app's setup and take its clicks.
foreach ($p in Get-Process MultitapHostSettings -ErrorAction SilentlyContinue) { foreach ($w in [ProbeView]::Windows($p.Id)) { [void][ProbeView]::ShowWindow($w.Key, 6) } }; Clear-View
# front.txt: which window had the keyboard, a line for every change. A key of the test that went elsewhere is found there.
Add-Type -TypeDefinition @'
using System; using System.IO; using System.Runtime.InteropServices; using System.Text; using System.Threading;
public static class ProbeFrontLog {
  [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr window, out uint process);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetWindowTextW(IntPtr window, StringBuilder text, int size);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassNameW(IntPtr window, StringBuilder text, int size);
  static string Say(IntPtr window) {
    if (window == IntPtr.Zero) return "no window"; uint of; GetWindowThreadProcessId(window, out of); var name = "?"; try { name = System.Diagnostics.Process.GetProcessById((int)of).ProcessName; } catch (Exception) { }
    var kind = new StringBuilder(100); GetClassNameW(window, kind, 100); var title = new StringBuilder(100); GetWindowTextW(window, title, 100); return name + " (" + of + ") " + kind + " \"" + title + "\"";
  }
  public static void Watch(string file) {
    var thread = new Thread(() => { var last = new IntPtr(-1); while (true) { var now = GetForegroundWindow(); if (now != last) { last = now; try { File.AppendAllText(file, DateTime.UtcNow.ToString("HH:mm:ss.fff") + " " + Say(now) + "\r\n"); } catch (Exception) { } } Thread.Sleep(15); } });
    thread.IsBackground = true; thread.Start();
  }
}
'@
[ProbeFrontLog]::Watch((Join-Path $Out 'front.txt'))
App-Step 'appInstall' { Run-Setup $appInstaller } -Needed
First-Use
# The Enter comes once the question is there: while a picture has just begun it takes longer than a second, and a key before it goes to the desktop.
# The app and its desktop share one screen here. A window of the desktop's that was open over the app and closed gives the keyboard to the window that
# lies above all others, the small test picture, and not to the app (after folderShown on Windows 2025: 52137655033, 52144281533). A person clicks then.
function Close-Desktop([string]$picture) {
  [void][ProbeView]::PostMessage((Session-Window), 0x10, [IntPtr]::Zero, [IntPtr]::Zero); $null = Wait-For 'the question' 15 { Find-Words $apps '^Disconnect\?' }; Start-Sleep 1; if ($picture) { Save-Screen $picture }
  $front = Front; if ([int]($front -replace '^.*\((\d+)\)$', '$1') -in @(App-Ids)) { [Probe.Keys]::Press(13, 0) } else { Write-Host "       the keyboard was with $front and not with the app: its button is clicked"; $null = Click-Words $apps '^Disconnect$' 10; Rest-Mouse }
  $null = Wait-For 'the end of the session' 15 { -not (Server-State).sessions }; $null = Wait-For 'the desktop list' 15 { Find-Words $apps $card }
}
function End-App { $script:stopped = $null; App-Step 'appEnd' { App-Ids | ForEach-Object { Stop-Process -Id $_ -Force }; $null = Wait-For 'the end of the session' 60 { -not ((Server-State).sessions | Where-Object attached) }; 'ended' } }
if ($Devices) { foreach ($name in $Devices -split ',') { . (Join-Path $here "$name.ps1") }; End-App; return }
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
# The server is updated under the stream: another one runs three seconds later, and the connection is still the same one.
App-Step 'appRestart' {
  $id = (Server-State).sessions[0].id; $at = Get-Date; $server = Invoke-RestMethod -Method Post "$control/restart?away=3000"
  $null = Wait-For 'the app and the Host again' 30 { $v = Server-State; $s = $v.sessions | Where-Object { $_.attached -and $_.ready }; if ($v.host.connected -and $s -and $s.id -eq $id) { $s } }; $backMs = [int]((Get-Date) - $at).TotalMilliseconds
  if ($server.streams -ne 1) { throw "the server handed no stream over: $($server | ConvertTo-Json -Compress)" }; $after = Good-Picture (Get-Date) 150
  $rows = @(App-Rows $at); $gap = ($rows | ForEach-Object { $_.values.videoGapMaxMs } | Measure-Object -Maximum).Maximum; $resumes = @($rows | Where-Object { $_.values.resumes } | ForEach-Object { "$($_.values.resumes) in $($_.values.resumeGapMs) ms, $($_.values.resumeDials) dials" }) -join '; '
  [ordered]@{ backMs = $backMs; server = $server; pictureGapMs = $gap; resumes = $resumes; paths = (@(Host-Rows $at 271 | ForEach-Object { "$($_.values.stage)/$($_.values.error)" }) -join ' '); after = $after }
}
# The Host is away as long as a Windows that starts again: the app waits with its window open and connects by itself,
# with no question and no click.
App-Step 'appHostAway' {
  $at = Get-Date; Stop-Service MultitapHost -Force
  try { $null = Wait-For 'the Host to be away' 20 { -not (Server-State).host.connected }; Start-Sleep 15; $words = (App-Words) -join ' / '; Save-Screen 'app-host-away'; Start-Sleep 25 } finally { Start-Service MultitapHost }
  $began = Get-Date; $null = Wait-For 'the app again by itself' 90 { $v = Server-State; $s = $v.sessions | Where-Object { $_.attached -and $_.ready }; if ($v.host.connected -and $s) { $s } }; $backMs = [int]((Get-Date) - $began).TotalMilliseconds; Rest-Mouse; Fill-Screen; $after = Good-Picture (Get-Date) 150
  [ordered]@{ awayMs = [int]($began - $at).TotalMilliseconds; backMs = $backMs; said = $words; after = $after }
}
# The server is off for two and a half minutes and its port is closed, as where no proxy stands before it: longer than a lost stream is
# kept. The window says that the server does not answer (earlier apps: that the network is gone), and connects by itself, with no click,
# once the server runs again and the Host has found it.
App-Step 'appServerAway' {
  if ([version]((Get-Item $app).VersionInfo.ProductVersion -replace '\+.*') -lt [version]'1.1.106') { return 'from 1.1.106' }
  $id = (Server-State).sessions[0].id; $window = [Windows.Automation.AutomationElement]::FromHandle((Session-Window)); $said = [ordered]@{}; $at = Get-Date
  $run = [PowerShell]::Create().AddScript('param($u) Invoke-RestMethod -Method Post $u').AddArgument("$control/restart?away=150000&closed=1"); $going = $run.BeginInvoke()
  $said.words = Wait-For 'what the window says of the server' 140 { $window.FindAll([Windows.Automation.TreeScope]::Descendants, [Windows.Automation.Condition]::TrueCondition) | ForEach-Object { $_.Current.Name -replace '\s+', ' ' } | Where-Object { $_ -match 'Server not responding' } | Select-Object -First 1 }
  $said.wordsMs = [int]((Get-Date) - $at).TotalMilliseconds; Save-Screen 'app-server-away'
  if (-not $going.AsyncWaitHandle.WaitOne(180000)) { throw 'the server is not back' }; $back = Get-Date; $said.server = $run.EndInvoke($going) | Select-Object awayMs, streams, taken
  $null = Wait-For 'a new connection by itself' 90 { $v = Server-State; $s = $v.sessions | Where-Object { $_.attached -and $_.ready -and $_.id -ne $id }; if ($v.host.connected -and $s) { $s } }
  $said.backMs = [int]((Get-Date) - $back).TotalMilliseconds; Rest-Mouse; Fill-Screen; $said.after = Good-Picture (Get-Date) 150; $said
}
Set-Content (Join-Path $Out 'busy') 'busy'
foreach ($way in 'clean', 'far', 'lossy', 'narrow', 'wireless', 'phone') { App-Step "line-$way" { Over-Line $way 15 } }
Remove-Item (Join-Path $Out 'busy'); $null = Invoke-RestMethod -Method Post "$control/line/clean"
App-Step 'appClose' { Close-Desktop 'app-close-question'; 'the desktop list is back' }
App-Step 'appAgain' {
  $again = Open-Desktop
  if ([version]((Get-Item $app).VersionInfo.ProductVersion -replace '\+.*') -ge [version]'1.1.87' -and -not $again.openedFull) { throw "left in full screen, opened in a window: $($again | ConvertTo-Json -Compress -Depth 4)" }; $again
}
# The same app for a long time: its desktop closed and opened again and again, with a lost connection in every fourth
# round. One row for each round in rounds.jsonl; what the app holds may not grow with every window (the first five
# rounds load what stays).
if ($AppRounds -gt 0) {
  function App-Holds { $id = @(App-Ids); if ($id.Count -ne 1) { throw "$($id.Count) processes of the app" }; $p = Get-Process -Id $id[0]; [ordered]@{ pid = $p.Id; privateMB = [int]($p.PrivateMemorySize64 / 1MB); handles = $p.HandleCount; threads = $p.Threads.Count; gdi = [Probe.Holds]::GetGuiResources($p.Handle, 0); user = [Probe.Holds]::GetGuiResources($p.Handle, 1) } }
  App-Step 'appRounds' {
    $first = $null; $last = $null; $slowest = 0; $whole = (App-Holds).pid
    for ($round = 1; $round -le $AppRounds; $round++) {
      Close-Desktop; Start-Sleep 1; $closed = App-Holds; if ($closed.pid -ne $whole) { throw "round ${round}: the app is another process" }
      $opened = Open-Desktop; Start-Sleep (3 + $round % 5); $cutMs = $null
      if ($round % 4 -eq 0) {
        $id = (Server-State).sessions[0].id; $at = Get-Date; $null = Invoke-RestMethod -Method Post "$control/cut"; Start-Sleep -Milliseconds 100
        $null = Wait-For 'the app again' 15 { (Server-State).sessions | Where-Object { $_.attached -and $_.ready -and $_.id -eq $id } }; $cutMs = [int]((Get-Date) - $at).TotalMilliseconds
      }
      $slowest = [Math]::Max($slowest, $opened.readyMs); $row = [ordered]@{ at = (Get-Date).ToUniversalTime().ToString('s'); round = $round; readyMs = $opened.readyMs; udpMs = $opened.udpMs; cutMs = $cutMs; closed = $closed; open = App-Holds }
      Add-Content (Join-Path $Out 'rounds.jsonl') ($row | ConvertTo-Json -Compress -Depth 4); if ($round -eq 5) { $first = $closed }; $last = $closed
    }
    $said = [ordered]@{ rounds = $AppRounds; slowestReadyMs = $slowest; after5 = $first; last = $last }
    if ($AppRounds -ge 20) { foreach ($limit in @('privateMB', 10), @('handles', 10), @('threads', 0.5), @('gdi', 1), @('user', 1)) { $grown = ($last[$limit[0]] - $first[$limit[0]]) / ($AppRounds - 5); if ($grown -gt $limit[1]) { throw "$($limit[0]) grows by $([Math]::Round($grown, 1)) with every window: $($said | ConvertTo-Json -Compress -Depth 4)" } } }
    $said
  }
}
End-App
