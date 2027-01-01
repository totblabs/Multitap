# minutes: 140
# modern standby
# The lock screen in the stream (lock-stream-v1): this Windows 11 is an approved local PC of the real server, its only display the Host's own. A stream is opened
# while it is locked, shows the lock screen, and is unlocked from there with a key; the desktop follows in the same stream at the size asked for. Then it is
# locked under the stream and opened with a key, a tap and the mouse; left and come back to; the Host's service is restarted while it is locked, also under
# an open stream; a stream begins while the clock lies over a desktop that is not locked (this machine has modern standby: its display goes off, Windows locks
# minutes later), and while the display is off with "Don't lock automatically" on; Windows locks itself after its 15 minutes; and the account gets a password,
# typed in the stream after a wrong one, by keys and by characters (lock-stream.mjs).
# A stream that nobody touches goes on for longer than those 15 minutes, and the display is turned off under another one.
# One machine does all of it in about 110 minutes; job-stream-hand, -dark, -itself, -password, -still, -still-on and -gone do a part each, side by side.
# The Host is the one of the run's installer, as it is installed; where the run has an unreleased program (host.zip), that lies over it. It has to have
# lock-stream-v1. Of the same release in this branch: server/ and lock-stream.mjs beside this file, and in tools/windows-desktop-qa viewer.mjs, lock-view.mjs,
# server.mjs and screen.ps1.
Get-Node; $root = 'C:\work\repo'; $qa = "$root\tools\windows-desktop-qa"; $out = (New-Item -ItemType Directory -Force C:\out\stream).FullName; $origin = 'http://127.0.0.1:8080'; $control = 'http://127.0.0.1:8181'
if (-not (Test-Path "$root\server\src\lock-stream.mjs")) { Say 'this branch has a server without lock-stream-v1'; return 1 }
Push-Location "$root\server"; & npm.cmd ci --ignore-scripts --no-audit --no-fund 2>&1 | Select-Object -Last 2 | ForEach-Object { Say "$_" }; Pop-Location
# The pictures are looked at here, each of them; without ffmpeg this job has proven nothing.
try { Invoke-WebRequest -UseBasicParsing 'https://github.com/BtbN/FFmpeg-Builds/releases/download/latest/ffmpeg-master-latest-win64-gpl.zip' -OutFile C:\work\ffmpeg.zip; Expand-Archive C:\work\ffmpeg.zip C:\work\ffmpeg -Force } catch { Say "ffmpeg: $_" }
$env:FFMPEG = (Get-ChildItem C:\work\ffmpeg -Recurse -Filter ffmpeg.exe -ErrorAction SilentlyContinue | Select-Object -First 1).FullName; if (-not $env:FFMPEG) { Say 'no ffmpeg: the pictures cannot be looked at'; return 1 }
try { $trial = (Invoke-WebRequest -UseBasicParsing -Method Head "$base/host.zip").StatusCode -eq 200 } catch { $trial = $false }
Install-TheHost -Only -AsItIs:(-not $trial); if ($trial) { if (-not (Use-TrialHost)) { return 1 } } else { Say "the Host as it is installed: MultitapHost.exe sha256 $((Get-FileHash "$env:ProgramFiles\Multitap\Host\bin\MultitapHost.exe").Hash)" }
Start-Audit; $since = Get-Date; Say "keep awake: $(Ask-Host @{ action = 'setKeepAwake'; enabled = $true })"; & powercfg.exe /change monitor-timeout-ac 0; Say-Power
# A notification would lie on the test picture.
$toasts = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\PushNotifications'; New-Item $toasts -Force | Out-Null; New-ItemProperty $toasts ToastEnabled -Value 0 -PropertyType DWord -Force | Out-Null; Get-Service WpnUserService* -ErrorAction SilentlyContinue | Restart-Service -Force -ErrorAction SilentlyContinue
$env:PROBE_PC = '1'; $env:PROBE_DEVICES = ''; $uuid = (Get-CimInstance Win32_ComputerSystemProduct).UUID.ToLowerInvariant()
$server = Start-Process node -ArgumentList "`"$qa\server.mjs`"", $origin, $uuid, 8181 -RedirectStandardOutput "$out\server.log" -RedirectStandardError "$out\server-errors.log" -PassThru -WindowStyle Hidden; $screen = $null; $code = 1
try {
  for ($i = 0; $i -lt 30; $i++) { try { $v = Invoke-RestMethod "$origin/healthz"; break } catch { Start-Sleep 1 } }; Say "server $($v.version)"
  # A machine without an SMBIOS UUID cannot be enrolled (QEMU gives one only with -uuid).
  $asked = Ask-Host @{ action = 'requestConnection'; origin = $origin; httpConsentOrigin = $origin }; Say "asked to connect: $asked"; if ($asked -notmatch '"ok":true') { return 1 }
  for ($i = 0; $i -lt 30; $i++) { $v = Invoke-RestMethod -Method Post "$control/approve"; if ($v.step -eq 'approve' -and $v.status -eq 200) { break }; Start-Sleep 1 }; Say "approved as a PC: $($v | ConvertTo-Json -Compress -Depth 6)"
  for ($i = 0; $i -lt 90; $i++) { $v = Invoke-RestMethod "$control/state"; if ($v.host.connected -and $v.host.capabilities.streaming) { break }; Start-Sleep 1 }; Say "the Host at the server: $($v.host | ConvertTo-Json -Compress -Depth 6)"; if (-not $v.host.capabilities.streaming) { return 1 }
  $screen = Start-Process powershell.exe -ArgumentList '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$qa\screen.ps1`"", '-Out', "`"$out`"" -PassThru -WindowStyle Hidden -RedirectStandardError "$out\screen-errors.txt"; Start-Sleep 6
  # Beside it, what a program of SYSTEM sees: locked or not, which desktop has the input and what is in front, each change with its time.
  Start-System beside "launch C:\out `"w7000`" beside-"
  $env:HOST_VERSION = (Get-Item "$env:ProgramFiles\Multitap\Host\bin\MultitapHost.exe").VersionInfo.ProductVersion; $env:GITHUB_ACTIONS = 'true'
  & node "$root\tools\win11-qa\lock-stream.mjs" $origin $control $out "$parts" 2>&1 | ForEach-Object { Say "$_" }; $code = $LASTEXITCODE; Say "lock-stream.mjs: exit $code, Windows is $(if (Get-Locked) { 'locked' } else { 'not locked' })"
  foreach ($file in Get-ChildItem $out -Filter '*-last.png') { Send $file.FullName $file.Name }
} finally {
  if (Get-Locked) { Open-Lock }; foreach ($one in $screen, $server) { if ($one -and -not $one.HasExited) { Stop-Process -Id $one.Id -Force } }
  $rows = @('events.previous.jsonl', 'events.jsonl' | ForEach-Object { Get-Content "C:\ProgramData\Multitap\Host\$_" -ErrorAction SilentlyContinue }); $rows | Set-Content C:\out\stream\host-events.jsonl -Encoding UTF8
  Say "the Host's rows of the lock:"; $mine = @($rows | Where-Object { $_ -match '"action":(201|210|312)\b|"stage":(244|246|266)\b' }); for ($i = 0; $i -lt $mine.Count; $i += 12) { Say ($mine[$i..([Math]::Min($i + 11, $mine.Count - 1))] -join "`n") }
  Say-Events $since }
$code
