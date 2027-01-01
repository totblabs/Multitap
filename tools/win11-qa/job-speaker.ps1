# minutes: 90
# modern standby
# no pictures
# The sound of a PC whose only output device goes away as the stream begins (virtual-speaker-v1), on a real Windows 11: this machine is an approved local PC of
# the real server, a program at its desktop plays a tone, and speaker.mjs hears it at the viewer's end. Two ways for the device to go, one after the other:
# hidden (the output goes and its card stays, as a display cable's does) and pulled (a USB headset of this virtual machine,
# pulled out from outside: machine.mjs, '!plug' and '!unplug'). Last a Windows without any device: hear and life, as on GitHub's own Windows Server.
# $onlyField (job-speaker-field): two cases alone. $onlyLoad (job-speaker-load, job-speaker-load-vm): the tone beside a program that works as a game does, which the controller's own driver does not hold
# without a hole; known and told, so it is a job of its own and no condition of a release. $onlyHidden (job-speaker-hidden): an output that goes, again and again. $asVm (job-speaker-vm): the same as a VM of the server's, whose sound is captured another way than a local PC's.
# $onlySize (job-speaker-size): the sound as the picture changes its size, with the released Host and the own card, then with this run's and both.
# $onlyLost (job-speaker-lost-vm): who loses 20 to 30 ms at a machine that is not busy, with the speaker and with the own card.
# $onlyLetGo (job-speaker-letgo): a tone that moves from one of two devices to another, first with the released Host, which knows no speaker, then with this run's.
# Needs of the same release in this branch server/ and tools/windows-desktop-qa; the run's unreleased Host (host.zip) where there is one.
Get-Node; $root = 'C:\work\repo'; $qa = "$root\tools\windows-desktop-qa"; $out = (New-Item -ItemType Directory -Force C:\out\speaker).FullName; $origin = 'http://127.0.0.1:8080'; $control = 'http://127.0.0.1:8181'
Push-Location "$root\server"; & npm.cmd ci --ignore-scripts --no-audit --no-fund 2>&1 | Select-Object -Last 2 | ForEach-Object { Say "$_" }; Pop-Location
try { Invoke-WebRequest -UseBasicParsing 'https://github.com/BtbN/FFmpeg-Builds/releases/download/latest/ffmpeg-master-latest-win64-gpl.zip' -OutFile C:\work\ffmpeg.zip; Expand-Archive C:\work\ffmpeg.zip C:\work\ffmpeg -Force } catch { Say "ffmpeg: $_" }
$env:FFMPEG = (Get-ChildItem C:\work\ffmpeg -Recurse -Filter ffmpeg.exe -ErrorAction SilentlyContinue | Select-Object -First 1).FullName; if (-not $env:FFMPEG) { Say 'no ffmpeg: the sound cannot be decoded'; return 1 }
$env:SOUND_EXE = 'C:\work\sound.exe'; Add-Type -TypeDefinition ([IO.File]::ReadAllText("$qa\sound.cs")) -OutputAssembly $env:SOUND_EXE -OutputType ConsoleApplication -ReferencedAssemblies System.dll, System.Core.dll, System.ServiceProcess.dll
Say "before the Host: $(& $env:SOUND_EXE list)"
if ($onlyLetGo -or $onlySize) { function Get-HostInstaller { $to = 'C:\work\Multitap-Host-1.1.122-windows-x64.exe'; Invoke-WebRequest -UseBasicParsing 'https://github.com/totblabs/Multitap/releases/download/v1.2.134/Multitap-Host-1.1.122-windows-x64.exe' -OutFile $to; if ((Get-FileHash $to).Hash -ne '56404BA5251A116ED5EA822D83903C5183FF2D0605F0918B89A57FBF25B3AFF9') { throw 'not the released Host' }; $to } }
Install-TheHost -Only; $trial = Use-TrialHost; $since = Get-Date; foreach ($what in 'monitor', 'standby') { & powercfg.exe /change "$what-timeout-ac" 0 }
$env:PROBE_PC = if ($asVm) { '' } else { '1' }; $env:PROBE_DEVICES = ''; $uuid = (Get-CimInstance Win32_ComputerSystemProduct).UUID.ToLowerInvariant()
$server = Start-Process node -ArgumentList "`"$qa\server.mjs`"", $origin, $uuid, 8181 -RedirectStandardOutput "$out\server.log" -RedirectStandardError "$out\server-errors.log" -PassThru -WindowStyle Hidden; $failed = @{} # a table: what a function writes into it stays
# This job runs as a scheduled task, below normal priority, and so does all it starts: beside a program that uses every processor the server and the viewer stood still for 24 s, and the server cut the
# viewer off, which had not answered for 10 s (run 53099149769). Both are other machines in real life.
(Get-Process -Id $PID).PriorityClass = 'Normal'; $server.PriorityClass = 'AboveNormal'
function Hear-It([string]$name, [string]$parts, [string]$how) {
  $to = (New-Item -ItemType Directory -Force "$out\$name").FullName; $env:SPEAKER_GOES = $how; & node "$qa\speaker.mjs" $origin $control $to $parts 2>&1 | ForEach-Object { Say "$name $_" }; $x = $LASTEXITCODE; Say "$name`: exit $x"; if ($x) { $failed[$name] = $x }
  # The Host's log turns over within one job, and Windows' own words about the device it installed are in setupapi.dev.log.
  foreach ($one in 'events.previous.jsonl', 'events.jsonl') { Copy-Item "C:\ProgramData\Multitap\Host\$one" $to -ErrorAction SilentlyContinue }; Copy-Item C:\Windows\INF\setupapi.dev.log $to -ErrorAction SilentlyContinue
  & tasklist.exe /svc /fo csv | Set-Content "$to\services.csv" -Encoding ASCII } # which services an svchost that took the processors holds
try {
  for ($i = 0; $i -lt 30; $i++) { try { $v = Invoke-RestMethod "$origin/healthz"; break } catch { Start-Sleep 1 } }; Say "server $($v.version)"
  $asked = Ask-Host @{ action = 'requestConnection'; origin = $origin; httpConsentOrigin = $origin }; Say "asked to connect: $asked"; if ($asked -notmatch '"ok":true') { return 1 }
  for ($i = 0; $i -lt 30; $i++) { $v = Invoke-RestMethod -Method Post "$control/approve"; if ($v.step -eq 'approve' -and $v.status -eq 200) { break }; Start-Sleep 1 }; Say "approved: $($v | ConvertTo-Json -Compress -Depth 6)"
  for ($i = 0; $i -lt 90; $i++) { $v = Invoke-RestMethod "$control/state"; if ($v.host.connected -and $v.host.capabilities.streaming) { break }; Start-Sleep 1 }; Say "the Host at the server: $($v.host | ConvertTo-Json -Compress -Depth 6)"; if (-not $v.host.capabilities.streaming) { return 1 }
  $env:HOST_VERSION = (Get-Item "$env:ProgramFiles\Multitap\Host\bin\MultitapHost.exe").VersionInfo.ProductVersion; $env:SPEAKER_HEADSET = '1'; $env:SPEAKER_BESIDE = "$out\beside.jsonl" # each stretch of the tone, by the device it went to, for the part judge
  # released, candidate (the program that is to ship) or trial (one of our own that differs from it): by the name of what the run laid over.
  $laid = (Get-Content "$root\tools\win11-qa\on-push.json" -Raw | ConvertFrom-Json).host; $able = $trial -or [version]($env:HOST_VERSION -replace '[^0-9.].*') -ge [version]'1.1.123'; $env:SPEAKER_HOST = if (-not $trial) { if ($able) { 'installer' } else { 'released' } } elseif ($laid -like 'host-trial*') { 'trial' } else { 'candidate' }; Say "the Host program: $env:SPEAKER_HOST $env:HOST_VERSION $((Get-FileHash "$env:ProgramFiles\Multitap\Host\bin\MultitapHost.exe").Hash)"
  # job-speaker-field: only what the records of a real PC show, on a machine of its own.
  if ($onlyField) { Hear-It 'field' 'field' ''; Hear-It 'judge' 'judge' '' }
  elseif ($onlyLost) { $card = @(Get-PnpDevice -PresentOnly | Where-Object { $_.InstanceId -like 'HDAUDIO\*' } | ForEach-Object InstanceId); $env:SPEAKER_MINUTES = '4'; Hear-It 'lost-card' 'lost' ''
    foreach ($one in $card) { & $env:SOUND_EXE card $one 0 | Out-Null }; Start-Sleep 5; Hear-It 'first' 'first' ''; $env:SPEAKER_MINUTES = '6'; Hear-It 'lost-speaker' 'lost' '' }
  elseif ($onlyLetGo -or $onlySize) {
    $env:SPEAKER_SCREEN = "$qa\screen.ps1"; if ($onlySize) { Hear-It 'size-released' 'size' '' } else { Press '!plug'; Start-Sleep 12; $env:SPEAKER_LETS_GO = 'two'; Hear-It 'two-released' 'letgo' '' }
    # This run's own installer over it, as a person does it by hand.
    $name = (Invoke-WebRequest -UseBasicParsing "$base/host.txt").Content.Trim(); Invoke-WebRequest -UseBasicParsing "$base/$name" -OutFile "C:\work\$name"; Get-Process MultitapHostSettings -ErrorAction SilentlyContinue | Stop-Process -Force
    $setup = Start-Process "C:\work\$name" -PassThru; if (-not $setup.WaitForExit(600000)) { throw 'the second installer did not end within 10 minutes' }; for ($i = 0; $i -lt 60 -and (Get-Service MultitapHost -ErrorAction SilentlyContinue).Status -ne 'Running'; $i++) { Start-Sleep 1 }; Start-Sleep 5; Get-Process MultitapHostSettings -ErrorAction SilentlyContinue | Stop-Process -Force
    for ($i = 0; $i -lt 90; $i++) { $v = Invoke-RestMethod "$control/state"; if ($v.host.connected -and $v.host.capabilities.streaming) { break }; Start-Sleep 1 }; $env:HOST_VERSION = (Get-Item "$env:ProgramFiles\Multitap\Host\bin\MultitapHost.exe").VersionInfo.ProductVersion; $env:SPEAKER_HOST = 'installer'
    Say "second installer exit $($setup.ExitCode); the Host program: installer $env:HOST_VERSION $((Get-FileHash "$env:ProgramFiles\Multitap\Host\bin\MultitapHost.exe").Hash), at the server: $($v.host.connected)"; if ([version]($env:HOST_VERSION -replace '[^0-9.].*') -lt [version]'1.1.123') { return 1 }
    if ($onlySize) { Hear-It 'size-final' 'size' ''; foreach ($one in @(Get-PnpDevice -PresentOnly | Where-Object { $_.InstanceId -like 'HDAUDIO\*' })) { & $env:SOUND_EXE card $one.InstanceId 0 | Out-Null }; Start-Sleep 5; Hear-It 'first' 'first' ''; Hear-It 'size-speaker' 'size' ''; if ($failed.Count) { return 1 } else { return 0 } }
    Hear-It 'two-final' 'letgo' ''; Press '!unplug'; Start-Sleep 8; $env:SPEAKER_LETS_GO = 'speaker'; Hear-It 'speaker-final' 'letgo' '' }
  elseif ($onlyHidden) { $env:SPEAKER_TIMES = '3'; $env:SPEAKER_UNTIL = '16'; Hear-It 'hidden' 'goes' 'hidden'; $env:SPEAKER_TIMES = ''; Hear-It 'judge' 'judge' '' } else {
  $card = @(Get-PnpDevice -PresentOnly | Where-Object { $_.InstanceId -like 'HDAUDIO\*' } | ForEach-Object InstanceId)
  function Set-Card([int]$on) { foreach ($one in $card) { & $env:SOUND_EXE card $one $on | Out-Null }; Start-Sleep 5 }
  $env:SPEAKER_ROUNDS = '30'; $env:SPEAKER_SCREEN = "$qa\screen.ps1"
  # The machine's own card first, and once more after the speaker: what is told beside it.
  if ($onlyLoad) { $env:SPEAKER_OWN = '1'; Hear-It 'load-card' 'load' ''; $env:SPEAKER_OWN = ''; if ($able) { Set-Card 0; Hear-It 'first' 'first' ''; Hear-It 'load' 'load' ''; Set-Card 1; Hear-It 'own' 'own' ''; Hear-It 'judge' 'judge' '' } } else {
  Hear-It 'own' 'own' ''; if ($able) { Set-Card 0; Hear-It 'first' 'first' ''; Hear-It 'life' 'life' ''; Set-Card 1; Hear-It 'own-again' 'own' '' }
  # Not tried: the card switched off under a running tone. Windows refuses it (CM_Disable_DevNode: 23, vetoed), also where it is forced (53104675222). Hidden and pulled are the two ways it really goes.
  Hear-It 'hidden' 'goes' 'hidden'
  # From here on without the card. The headset is the only device, and is pulled out.
  Set-Card 0; Press '!plug'; Start-Sleep 10
  Hear-It 'pulled' 'goes' 'pulled'; Press '!unplug'; Start-Sleep 5
  Hear-It 'none' 'hear' ''; if ($able) { Hear-It 'idle' 'idle' '' }; Hear-It 'judge' 'judge' '' } }
} finally {
  if ($server -and -not $server.HasExited) { Stop-Process -Id $server.Id -Force }
  $rows = @('events.previous.jsonl', 'events.jsonl' | ForEach-Object { Get-Content "C:\ProgramData\Multitap\Host\$_" -ErrorAction SilentlyContinue }); $rows | Set-Content "$out\host-events.jsonl" -Encoding UTF8
  Say "the Host's rows of the sound:"; $mine = @($rows | Where-Object { $_ -match '"action":(297|313)\b' }); for ($i = 0; $i -lt $mine.Count; $i += 12) { Say ($mine[$i..([Math]::Min($i + 11, $mine.Count - 1))] -join "`n") }
  Say "after everything: $(& $env:SOUND_EXE list)"; Say-Events $since }
if ($failed.Count) { Say "failed: $(($failed.Keys | Sort-Object) -join ', ')"; 1 } else { 0 }
