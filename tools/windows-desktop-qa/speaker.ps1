# From run.ps1 (-Speaker <parts>): the sound of a desktop that has no sound device (virtual-speaker-v1). GitHub's Windows has none: the case itself. A
# program at the desktop (sound.cs) plays a tone as programs do, and speaker.mjs hears it at the viewer's end. Nothing is installed for it.
if ($Speaker -eq 'sizes') { . (Join-Path $here 'sizes.ps1'); return }
Get-Process MultitapHostSettings -ErrorAction SilentlyContinue | Stop-Process -Force
if ($screen -and -not $screen.HasExited) { Stop-Process -Id $screen.Id -Force; $null = $screen.WaitForExit(5000) }
$env:HOST_VERSION = "$hostVersion"; if (-not $env:SPEAKER_HOST) { $env:SPEAKER_HOST = 'released' }; Write-Host "the Host program: $env:SPEAKER_HOST $hostVersion $((Get-FileHash (Join-Path $bin 'MultitapHost.exe')).Hash)"; $env:SPEAKER_SCREEN = Join-Path $here 'screen.ps1'; $env:SOUND_EXE = Join-Path $Out 'sound.exe'
Add-Type -TypeDefinition ([IO.File]::ReadAllText((Join-Path $here 'sound.cs'))) -OutputAssembly $env:SOUND_EXE -OutputType ConsoleApplication -ReferencedAssemblies System.dll, System.Core.dll, System.ServiceProcess.dll
# The server and the viewer are other machines in real life: a busy desktop does not hold them up. What is started from here begins below normal otherwise.
(Get-Process -Id $PID).PriorityClass = 'Normal'; Get-Process node -ErrorAction SilentlyContinue | ForEach-Object { try { $_.PriorityClass = 'AboveNormal' } catch { Write-Host "priority of $($_.Id): $_" } }
# The sound the apps ask for is Opus: without ffmpeg this has proven nothing.
if (-not $env:FFMPEG) {
  if (Get-Command ffmpeg -ErrorAction SilentlyContinue) { $env:FFMPEG = 'ffmpeg' } else {
    $zip = Join-Path $env:TEMP 'ffmpeg.zip'; $to = Join-Path $env:TEMP 'probe-ffmpeg'; Invoke-WebRequest -UseBasicParsing 'https://github.com/BtbN/FFmpeg-Builds/releases/download/latest/ffmpeg-master-latest-win64-gpl.zip' -OutFile $zip; Expand-Archive $zip $to -Force
    $env:FFMPEG = (Get-ChildItem $to -Recurse -Filter ffmpeg.exe | Select-Object -First 1).FullName; if (-not $env:FFMPEG) { throw 'no ffmpeg: the sound cannot be decoded' } }
}
$null = Step 'soundTools' { & node --test (Join-Path $here 'sound.test.mjs') | Select-String '^# (pass|fail|skipped)|^not ok|tests|pass|fail|skip' | ForEach-Object { "$_" }; if ($LASTEXITCODE) { throw "the measuring itself is wrong: $LASTEXITCODE" } }
# A server does not start Windows Audio by itself; Windows 10 and 11 do. Without it nobody can say whether there is a device.
$null = Step 'soundService' {
  $was = Get-CimInstance Win32_Service -Filter "Name='Audiosrv'"; $asItWas = & $env:SOUND_EXE list
  Set-Service Audiosrv -StartupType Automatic; Start-Service Audiosrv; Start-Sleep 2
  [ordered]@{ was = "$($was.State) $($was.StartMode)"; sound = ($asItWas | ConvertFrom-Json | Select-Object audio, builder, asked, default); now = "$((Get-Service Audiosrv).Status)"; usb = @(Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -like '*USBIP*' } | ForEach-Object { "$($_.InstanceId) $($_.FriendlyName) $($_.Status)" }) }
}
foreach ($part in $Speaker -split ',') { $null = Step "speaker-$part" {
  $folder = (New-Item -ItemType Directory -Force (Join-Path $Out "speaker-$part")).FullName
  & node (Join-Path $here 'speaker.mjs') $origin $control $folder $part | Write-Host; $code = $LASTEXITCODE
  try { (Invoke-Host @{ action = 'logs' } 30) | ConvertTo-Json -Depth 8 | Set-Content (Join-Path $folder 'host-log.json') -Encoding UTF8 } catch { "no Host log: $_" }
  if ($code) { throw "speaker.mjs exit $code" }; "see speaker-$part\speaker-$part.json"
} }
# After the removal (run.ps1 calls it): no speaker may be there, and what Windows remembers of it is told.
function Get-SpeakerLeft {
  $v = & $env:SOUND_EXE list | ConvertFrom-Json; $nodes = @($v.nodes | Where-Object { $_.id -like 'USB\VID_1209&PID_0003*' }); $outputs = @($v.outputs | Where-Object { $_.name -like '*Multitap*' })
  if (@($nodes | Where-Object here).Count -or @($outputs | Where-Object state -eq 'active').Count) { throw ($v | ConvertTo-Json -Compress -Depth 5) }
  [ordered]@{ remembered = @($nodes | ForEach-Object { "$($_.id) $($_.name)" }); outputs = @($outputs | ForEach-Object { "$($_.name) $($_.state)" }) }
}
