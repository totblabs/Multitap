# minutes: 110
# no pictures
# What the real Windows app plays while its window changes its size: the app on a Windows 11 with a sound card, used as a person uses it, and every sample its output device is given (sound.exe record).
# The desktop is the stand-in Host of tools/android-device-qa/host.mjs, on the machine outside (snd.yml starts it there): its tone says which moment of the desktop is heard, and a new size takes the time it took on a
# real Windows. First the released app, with the sound of a Host before sound-over-size-v1 and with it; then this run's unreleased app (app.zip), with both again; and the released one once more behind it.
Get-Node; $root = 'C:\work\repo'; $Out = (New-Item -ItemType Directory -Force C:\out\app-sound).FullName; $origin = 'http://10.0.2.2:8080'; $control = 'http://10.0.2.2:8081'; $sound = 'C:\work\sound.exe'
Add-Type -TypeDefinition ([IO.File]::ReadAllText("$root\tools\windows-desktop-qa\sound.cs")) -OutputAssembly $sound -OutputType ConsoleApplication -ReferencedAssemblies System.dll, System.Core.dll, System.ServiceProcess.dll
foreach ($what in 'monitor', 'standby') { & powercfg.exe /change "$what-timeout-ac" 0 }; (Get-Process -Id $PID).PriorityClass = 'Normal'
. "$root\tools\windows-desktop-qa\steps.ps1"; . "$root\tools\windows-app-qa\app.ps1"; $bad = @()
function State { Invoke-RestMethod "$control/state" }
function Act([string]$name) { $null = Invoke-RestMethod -Method Post "$control/do/$name" }
function Connect {
  $before = State; $null = Click-Words $apps '^Stream$' 30; $null = Wait-For 'the question' 15 { Find-Words $apps '^Connect to Probe desktop' }; $null = Click-Words $apps '^Connect$' 10
  $null = Wait-For 'session.start at the Host' 20 { (State).starts -gt $before.starts }; $null = Wait-For 'the picture' 30 { $w = Session-Window; $w -and [ProbeView]::Picture($w) }
  # The note about the toolbar, once for a new user.
  $note = [ProbeView]::Amber((Session-Window)); if ($note) { Click $note[0] $note[1]; Start-Sleep 1 }; $null = Wait-For 'video on UDP' 20 { (State).path -eq 'udp' }; "$((State).encoded)" }
$room = [Windows.Forms.Screen]::PrimaryScreen.WorkingArea; $parts = 0.6, 0.85, 0.7
function Size-Window([int]$n) { $p = $parts[$n % 3]; [void][ProbeView]::SetWindowPos((Session-Window), [IntPtr]::Zero, $room.X + 10, $room.Y + 10, [int]($room.Width * $p), [int]($room.Height * $p), 0x14); [int]($room.Width * $p) }
function Round-Sizes { foreach ($n in 0..2) { $null = Size-Window $n; Start-Sleep 3 } }
# One part: the sound of so many changes, 3.5 s apart; -fast: five of them within four seconds, and then a pause; -holes: no change at all, only a piece of the sound lost at the desktop each time.
function Hear([string]$name, [string]$host_, [int]$changes = 24, [string]$path = 'udp', [switch]$fast, [switch]$holes) {
  $of = $(if ($holes) { 'holes' } else { 'sizes' })
  Act "sound$host_"; Act $(if ($path -eq 'udp') { 'udpon' } else { 'udpoff' }); Round-Sizes; $null = Wait-For "the path $path" 20 { (State).path -eq $path }; $s = State; $was = @($s.$of).Count; $requests = $s.keyRequests; $starts = $s.starts
  $raw = "C:\work\$name.pcm"; $told = "$Out\$name-record.json"; $stop = "C:\work\$name.stop"; $p = Start-Process $sound -ArgumentList 'record', $raw, $stop -PassThru -WindowStyle Hidden -RedirectStandardOutput $told; $null = $p.Handle; Start-Sleep 6
  foreach ($n in 0..($changes - 1)) { if ($holes) { Act hole } else { $null = Size-Window $n }; Start-Sleep -Milliseconds $(if ($fast -and $n % 5 -ne 4) { 800 } else { 3500 }) }; New-Item $stop | Out-Null; if (-not $p.WaitForExit(15000)) { $p.Kill(); throw 'the recorder did not end' }
  # This Windows' clock less the clock out there, from the quickest of a few questions.
  $best = 1e9; $less = 0; foreach ($i in 1..12) { $a = [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds(); $there = (State).now; $b = [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds(); if ($b - $a -lt $best) { $best = $b - $a; $less = ($a + $b) / 2 - $there } }
  $s = State; if ($s.starts -ne $starts) { throw 'a new session instead of the same one' }; if ($s.path -ne $path) { throw "the path became $($s.path)" }; $s | ConvertTo-Json -Depth 8 | Set-Content "$Out\$name-state.json" -Encoding UTF8
  $said = & node "$root\tools\win11-qa\app-sound.mjs" $raw $told "$Out\$name-state.json" ([string]$less) $was "$Out\$name.json" $of 2>&1 | ForEach-Object { "$_" }; if ($LASTEXITCODE) { throw "app-sound.mjs: $said" }
  Say "$name`: $said clock $([int]$less) ms (+- $([int]($best / 2))), key requests $($s.keyRequests - $requests)"; $r = Get-Content -Raw "$Out\$name.json" | ConvertFrom-Json; Add-Member -InputObject $r -NotePropertyName name -NotePropertyValue $name; $r }
# How long until the picture of the new size is there, looked at on the screen; in a part of its own, as the look costs this machine time. The picture before it stays, fitted to the window and still; the new one
# begins with its white square at the left (make-clip.sh): the time counts until that square is seen to walk there, so a look longer than it took.
function See([string]$name, [int]$changes = 12) {
  Round-Sizes; $all = foreach ($n in 0..($changes - 1)) { $was = "$((State).encoded)"; $at = [Diagnostics.Stopwatch]::StartNew(); $null = Size-Window $n; $ms = -1; $still = $null
    while ($ms -lt 0 -and $at.ElapsedMilliseconds -lt 6000) { Start-Sleep -Milliseconds 10; if ($null -eq $still) { if ("$((State).encoded)" -eq $was) { continue } }; $p = [ProbeView]::Picture((Session-Window)); if (-not $p) { continue }; if ($null -ne $still -and $p[4] -ge 0 -and $p[4] -lt 250 -and $p[4] -ne $still) { $ms = [int]$at.ElapsedMilliseconds }; $still = $p[4] }; Start-Sleep -Milliseconds 2500; $ms }
  $sorted = @($all | Sort-Object); Say "$name`: the new picture after $($all -join ' ') ms, median $($sorted[[Math]::Floor($sorted.Count / 2)])"; if ($all -contains -1) { $script:bad += "$name`: no new picture within 6 s" } }
function Say-App { foreach ($one in 'Multitap.exe', 'data\app.so') { Say "$one $((Get-FileHash (Join-Path (Split-Path $app) $one)).Hash)" } }
function Use-App([string]$from) { App-Ids | ForEach-Object { Stop-Process -Id $_ -Force }; Start-Sleep 3; Copy-Item "$from\*" (Split-Path $app) -Recurse -Force; Say-App; Start-App; $null = Wait-For 'the sign-in' 60 { Find-Words $apps '^Sign in$' }; $null = Wait-Calm; Sign-In; $null = Wait-For 'the desktop list' 40 { Find-Words $apps '^Stream$' }; Connect }
try {
  $null = Wait-For 'the server' 300 { State }; Say "server $((State).version), screen $([Windows.Forms.Screen]::PrimaryScreen.Bounds), sound $(& $sound list)"
  # Is a tone heard at all, and without holes of this machine's own.
  $p = Start-Process $sound -ArgumentList 'record', 'C:\work\try.pcm', 'C:\work\try.stop' -PassThru -WindowStyle Hidden -RedirectStandardOutput "$Out\try-record.json"; $null = $p.Handle; Start-Sleep 1; & $sound tone "$Out\try-tone.jsonl" 6 10 | Out-Null; New-Item C:\work\try.stop | Out-Null; $null = $p.WaitForExit(10000); Say "a tone of 6 s: $(Get-Content -Raw "$Out\try-record.json")"
  $name = (Invoke-WebRequest -UseBasicParsing "$base/client.txt").Content.Trim(); Invoke-WebRequest -UseBasicParsing "$base/$name" -OutFile "C:\work\$name"; Invoke-WebRequest -UseBasicParsing "$base/app.zip" -OutFile C:\work\app.zip; Expand-Archive C:\work\app.zip C:\work\trial-app -Force
  Say "setup: $(Run-Setup "C:\work\$name" | ConvertTo-Json -Compress)"; $null = Wait-Calm; First-Use; Say "first use: $(($steps | ForEach-Object { "$($_.name) $($_.ok) $($_.error)" }) -join '; ')"; if ($stopped) { throw $stopped }
  Copy-Item (Split-Path $app) C:\work\released-app -Recurse; Say-App; Say "connected: $(Connect)"; $rows = @()
  $rows += Hear 'released-before' 'ends'; $rows += Hear 'released-fast' 'ends' 20 'udp' -fast; $rows += Hear 'released-keeps' 'keeps'; $rows += Hear 'released-holes' 'keeps' 16 -holes; See 'released'
  Say "connected: $(Use-App C:\work\trial-app)"; $rows += Hear 'trial-keeps' 'keeps'; $rows += Hear 'trial-fast' 'keeps' 20 'udp' -fast; $rows += Hear 'trial-before' 'ends'; $rows += Hear 'trial-holes' 'keeps' 16 -holes; $rows += Hear 'trial-websocket' 'keeps' 12 'websocket'; Act udpon; See 'trial'
  Say "connected: $(Use-App C:\work\released-app)"; $rows += Hear 'released-again' 'ends' 12
  $of = { param($name) $rows | Where-Object { $_.name -eq $name } }
  foreach ($r in $rows) { if ($r.changes -lt $(if ($r.name -match 'fast') { 10 } elseif ($r.name -match 'websocket|again') { 12 } elseif ($r.name -match 'holes') { 16 } else { 24 })) { $bad += "$($r.name): only $($r.changes) changes" }; if ($r.level -lt 500) { $bad += "$($r.name): almost no sound ($($r.level))" }; if ($r.twiceMs.most -gt 40) { $bad += "$($r.name): $($r.twiceMs.most) ms heard twice" } }
  if ((& $of 'released-before').longestMs.median -lt 300) { $bad += 'the released app was not silent: this shows nothing' }; if ((& $of 'trial-keeps').longestMs.median -gt 100) { $bad += "the new app is silent for $((& $of 'trial-keeps').longestMs.median) ms" }
  # What the app makes up for lost sound fades away; the packets that come after it are played, not made up again and again.
  if ((& $of 'trial-holes').weakMs.most -gt 150) { $bad += "the new app's sound was broken for $((& $of 'trial-holes').weakMs.most) ms after a piece of it was lost" }
} catch { $bad += "$_"; Say "ERROR $_ $($_.ScriptStackTrace)"; Save-Screen 'error'; try { Say "on the screen: $((Words | Select-Object -First 60) -join ' | ')" } catch { } }
finally { try { [Text.Encoding]::UTF8.GetString((Invoke-WebRequest "$control/events" -UseBasicParsing).RawContentStream.ToArray()) | Set-Content "$Out\events.json" -Encoding UTF8 } catch { }; $logs = Join-Path (App-Data) 'Logs'; if (Test-Path $logs) { Copy-Item -Recurse $logs "$Out\logs" }
  Get-WinEvent -FilterHashtable @{ LogName = 'Application'; Id = 1000, 1001, 1002; StartTime = $began } -ErrorAction SilentlyContinue | ForEach-Object { Say "Windows noted: $($_.Message.Substring(0, [Math]::Min(500, $_.Message.Length)))" } }
if ($bad) { Say "failed: $($bad -join '; ')"; 1 } else { 0 }
