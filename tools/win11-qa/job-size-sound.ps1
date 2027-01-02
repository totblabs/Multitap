# minutes: 150
# modern standby
# no pictures
# How long the sound is away when the picture changes its size (size-sound.mjs), on a real Windows 11: with the machine's own sound card, then with the card switched off and the virtual speaker in its place;
# first with the released Host, with this run's unreleased one (host.zip) after it on the same machine, where there is one, and with the released one again. Here the machine is a VM of the server's, whose sound is captured from the output device;
# $asPc (job-size-sound-pc): a local PC's, whose own speakers stay silent and whose sound is taken from the programs (process loopback).
# It writes traces. What an app would play of them: tools/windows-desktop-qa/size-sound-heard.cpp, afterwards.
Get-Node; $root = 'C:\work\repo'; $qa = "$root\tools\windows-desktop-qa"; $out = (New-Item -ItemType Directory -Force C:\out\size-sound).FullName; $origin = 'http://127.0.0.1:8080'; $control = 'http://127.0.0.1:8181'
Push-Location "$root\server"; & npm.cmd ci --ignore-scripts --no-audit --no-fund 2>&1 | Select-Object -Last 2 | ForEach-Object { Say "$_" }; Pop-Location
$env:SOUND_EXE = 'C:\work\sound.exe'; Add-Type -TypeDefinition ([IO.File]::ReadAllText("$qa\sound.cs")) -OutputAssembly $env:SOUND_EXE -OutputType ConsoleApplication -ReferencedAssemblies System.dll, System.Core.dll, System.ServiceProcess.dll
Install-TheHost -Only; $since = Get-Date; foreach ($what in 'monitor', 'standby') { & powercfg.exe /change "$what-timeout-ac" 0 }
$env:PROBE_PC = if ($asPc) { '1' } else { '' }; $env:PROBE_DEVICES = ''; $uuid = (Get-CimInstance Win32_ComputerSystemProduct).UUID.ToLowerInvariant()
$server = Start-Process node -ArgumentList "`"$qa\server.mjs`"", $origin, $uuid, 8181 -RedirectStandardOutput "$out\server.log" -RedirectStandardError "$out\server-errors.log" -PassThru -WindowStyle Hidden; $failed = @{}
(Get-Process -Id $PID).PriorityClass = 'Normal'; $server.PriorityClass = 'AboveNormal'
function Wait-Host { for ($i = 0; $i -lt 90; $i++) { $v = Invoke-RestMethod "$control/state"; if ($v.host.connected -and $v.host.capabilities.streaming) { break }; Start-Sleep 1 }; $v }
function Keep-Rows([string]$to) { foreach ($one in 'events.previous.jsonl', 'events.jsonl') { Copy-Item "C:\ProgramData\Multitap\Host\$one" $to -ErrorAction SilentlyContinue } }
function Measure-Sizes([string]$name, [string]$parts) { $to = (New-Item -ItemType Directory -Force "$out\$name").FullName; & node "$qa\size-sound.mjs" $origin $control $to $parts 2>&1 | ForEach-Object { $t = "$name $_"; for ($i = 0; $i -lt $t.Length; $i += 5500) { Say $t.Substring($i, [Math]::Min(5500, $t.Length - $i)) } }; $x = $LASTEXITCODE; Say "$name`: exit $x"; if ($x) { $failed[$name] = $x }; Keep-Rows $to; if (-not (Get-Process MultitapHost -ErrorAction SilentlyContinue)) { Say "$name`: no Host runs" } }
function Measure-Host([string]$name) {
  $env:HOST_VERSION = (Get-Item "$env:ProgramFiles\Multitap\Host\bin\MultitapHost.exe").VersionInfo.ProductVersion; Say "$name`: Host $env:HOST_VERSION $((Get-FileHash "$env:ProgramFiles\Multitap\Host\bin\MultitapHost.exe").Hash)"
  Set-Card 1; Say "$name card: $(& $env:SOUND_EXE list)"; Measure-Sizes "$name-card" $(if ($parts) { $parts } else { 'one,fast,wss,pcm,quiet,both' })
  Set-Card 0; Measure-Sizes "$name-speaker" $(if ($parts) { $parts } else { 'one,fast,quiet' }) }
try {
  for ($i = 0; $i -lt 30; $i++) { try { $v = Invoke-RestMethod "$origin/healthz"; break } catch { Start-Sleep 1 } }; Say "server $($v.version)"
  $asked = Ask-Host @{ action = 'requestConnection'; origin = $origin; httpConsentOrigin = $origin }; Say "asked to connect: $asked"; if ($asked -notmatch '"ok":true') { return 1 }
  for ($i = 0; $i -lt 30; $i++) { $v = Invoke-RestMethod -Method Post "$control/approve"; if ($v.step -eq 'approve' -and $v.status -eq 200) { break }; Start-Sleep 1 }; Say "approved: $($v | ConvertTo-Json -Compress -Depth 6)"
  $v = Wait-Host; Say "the Host at the server: $($v.host | ConvertTo-Json -Compress -Depth 6)"; if (-not $v.host.capabilities.streaming) { return 1 }
  $card = @(Get-PnpDevice -PresentOnly | Where-Object { $_.InstanceId -like 'HDAUDIO\*' } | ForEach-Object InstanceId)
  function Set-Card([int]$on) { foreach ($one in $card) { & $env:SOUND_EXE card $one $on | Out-Null }; Start-Sleep 5 }
  if (-not $onlyTrial) { Measure-Host 'released' }
  $bin = "$env:ProgramFiles\Multitap\Host\bin"; Copy-Item $bin C:\work\released-bin -Recurse; Set-Card 1
  if (Use-TrialHost) { $v = Wait-Host; Say "again at the server: $($v.host.connected)"; Measure-Host 'trial'
    # The released one again behind it: what the machine itself became quicker or slower by meanwhile.
    if (-not $onlyTrial) { Set-Card 1; Stop-Service MultitapHost -Force; Get-Process MultitapHost -ErrorAction SilentlyContinue | Stop-Process -Force; Start-Sleep 2; Copy-Item C:\work\released-bin\* $bin -Force; Start-Service MultitapHost; Start-Sleep 3; Wait-Host | Out-Null
      Say "released again: $((Get-FileHash "$bin\MultitapHost.exe").Hash)"; Measure-Sizes 'released-again' 'one,both' } } elseif ($onlyTrial) { return 1 }
} finally {
  if ($server -and -not $server.HasExited) { Stop-Process -Id $server.Id -Force }; Keep-Rows $out; Say-Events $since
  Get-WinEvent -FilterHashtable @{ LogName = 'Application'; Id = 1000, 1001; StartTime = $since } -ErrorAction SilentlyContinue | ForEach-Object { Say "Windows noted: $($_.Message.Substring(0, [Math]::Min(700, $_.Message.Length)))" } }
if ($failed.Count) { Say "failed: $(($failed.Keys | Sort-Object) -join ', ')"; 1 } else { 0 }
