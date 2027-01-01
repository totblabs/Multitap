# From run.ps1 (-LockScreen): this machine is a PC of the server's (server.mjs, PROBE_PC), or with -LockVm a VM of a made-up Proxmox. Its Windows is locked, and the lock screen is opened in the
# stream the way a person does it in the apps (lock-screen.mjs): with a password by the places of the keys, by its characters, after a wrong one,
# without a password, locked under the stream, with a display that cannot be prepared, with the real display taken away so that only the Host's own is left, with the screen turned off, and
# after a restart of the Host's service. After each unlock the desktop has to go on in the same stream. The password of the account that runs this is
# changed: never on a machine somebody uses. A real Windows 11, with its clock and its modern standby, is tools/win11-qa/job-stream.ps1.
Add-Type -Name Lock -Namespace Probe -MemberDefinition '[DllImport("user32", SetLastError=true)] public static extern bool LockWorkStation(); [DllImport("user32")] public static extern IntPtr SendMessageTimeout(IntPtr window, uint message, IntPtr first, IntPtr second, uint flags, uint ms, out IntPtr answer);'
Get-Process MultitapHostSettings -ErrorAction SilentlyContinue | Stop-Process -Force
# The pictures are looked at here, each of them; without ffmpeg this has proven nothing.
if (-not (Get-Command ffmpeg -ErrorAction SilentlyContinue)) {
  $zip = Join-Path $env:TEMP 'ffmpeg.zip'; $to = Join-Path $env:TEMP 'probe-ffmpeg'; Invoke-WebRequest -UseBasicParsing 'https://github.com/BtbN/FFmpeg-Builds/releases/download/latest/ffmpeg-master-latest-win64-gpl.zip' -OutFile $zip; Expand-Archive $zip $to -Force
  $env:FFMPEG = (Get-ChildItem $to -Recurse -Filter ffmpeg.exe | Select-Object -First 1).FullName; if (-not $env:FFMPEG) { throw 'no ffmpeg: the pictures cannot be looked at' }
}
# The helper of the lock screen, by its command line; none may be left when nobody looks.
function Get-Helpers { @(Get-CimInstance Win32_Process -Filter "Name='MultitapHost.exe'" | Where-Object CommandLine -like '*--lock-stream-helper-v1*' | ForEach-Object { "$($_.ProcessId) session $($_.SessionId)" }) }
function Get-Reason { (Invoke-RestMethod "$control/state").host.capabilities.consoleRecoveryReason }
# Another process each time: this one keeps the screens it saw first. Encoded, or its quotes are lost on the way.
$askScreens = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes('Add-Type -AssemblyName System.Windows.Forms; [Windows.Forms.Screen]::AllScreens | ForEach-Object { "$($_.DeviceName) $($_.Bounds.Width)x$($_.Bounds.Height)$(if ($_.Primary) { '' primary'' })" }'))
function Get-Screens { @(& powershell.exe -NoProfile -EncodedCommand $askScreens 2>$null) }
function Set-OwnPassword([string]$word) {
  if ($word) { Set-LocalUser -Name $env:USERNAME -Password (ConvertTo-SecureString $word -AsPlainText -Force) }
  else { & net.exe user $env:USERNAME '""' | Out-Null; if ($LASTEXITCODE) { throw "no empty password here: $LASTEXITCODE" } }
}
# The lock screen of GitHub's Windows Server 2022 names nobody to sign in as, with or without Multitap: there is nowhere to type a password. What can be
# looked at there is the picture, a key, the restart and the refusal; it stays locked from the first lock on.
$unlocks = [Environment]::OSVersion.Version.Build -ge 26000
# The app's part, and what it wrote down. No helper may be left afterwards.
function Look-At([string]$name, [string]$how, [string]$word) {
  $env:LOCK_PASSWORD = $word; try { & node (Join-Path $here 'lock-screen.mjs') $origin $control $Out $how $name | Write-Host; $code = $LASTEXITCODE } finally { $env:LOCK_PASSWORD = '' }
  $left = $null; for ($i = 0; $i -lt 20; $i++) { $left = Get-Helpers; if (-not $left) { break }; Start-Sleep -Milliseconds 500 }
  $told = Get-Content -LiteralPath (Join-Path $Out "lock-$name.json") -Raw -Encoding UTF8 | ConvertFrom-Json
  if ($code) { throw "$name`: exit $code $($told.steps[-1] | ConvertTo-Json -Compress -Depth 6)" }; if ($left) { throw "$name`: helpers left: $($left -join ', ')" }
  @($told.steps | ForEach-Object { "$($_.ms) $($_.what) $($_.value | ConvertTo-Json -Compress -Depth 6)" })
}
function Lock-It { if (-not [Probe.Lock]::LockWorkStation()) { throw 'Windows did not take the lock' }; $null = Wait-For 'the Host to say it is locked' 30 { (Get-Reason) -eq 'windows_session_locked' } }
function Test-Lock([string]$name, [string]$how, [string]$word, [scriptblock]$between) {
  if ($unlocks -and (Get-Reason) -eq 'windows_session_locked') { throw 'still locked from before' }; Lock-It; if ($between) { & $between }; Look-At $name $how $word }
# Windows 10 and 11 lock without Ctrl+Alt+Del and a server asks for it, so this machine is made like the PCs this is for.
function Set-AskForKeys([bool]$ask) { Set-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\System' DisableCAD ([int](-not $ask)) -Type DWord }
# This session is taken from the machine's own screen, and given back to it by SYSTEM, which needs no password for that; a Windows that was locked comes back
# open (53140329304). What is asked for meanwhile, and what it said, is given back.
function Away-And-Back([scriptblock]$meanwhile) {
  $mine = (Get-Process -Id $PID).SessionId; & tsdiscon.exe $mine; if ($LASTEXITCODE) { throw "tsdiscon: $LASTEXITCODE" }
  try { & $meanwhile } finally { $null = & schtasks.exe /create /f /tn ProbeGiveBack /ru SYSTEM /sc once /st 00:00 /tr "tscon.exe $mine /dest:console"; $null = & schtasks.exe /run /tn ProbeGiveBack }
  $null = Wait-For 'this session to be back at the screen' 60 { @((& query.exe session 2>$null) -match "console\s+\S+\s+$mine\s+Active") }; $null = & schtasks.exe /delete /f /tn ProbeGiveBack
}
$asks = @('SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\System', 'SOFTWARE\Microsoft\Windows NT\CurrentVersion\Winlogon' | ForEach-Object { "$((Get-ItemProperty "HKLM:\$_").DisableCAD)" }) -join ' / '
$lockWord = 'Pv-lock7'
$null = Step 'lockSetup' { Set-OwnPassword $lockWord; Set-AskForKeys $false; $ready = Look-At 'ready' 'ready' ''; [ordered]@{ user = $env:USERNAME; disableCADWas = $asks; screens = Get-Screens; ready = $ready } }
if (-not $unlocks) { $null = Step 'lockUnder' { Look-At 'under' 'under,watch,key' $lockWord } }
if ($unlocks) {
$null = Step 'lockPlaces' { Test-Lock 'places' 'key,places' $lockWord }
$null = Step 'lockWrong' { Test-Lock 'wrong' 'click,wrong,letters' $lockWord }
$null = Step 'lockUnder' { Look-At 'under' 'under,tap,places' $lockWord }
# Only looked at and left: it stays locked, and is opened a second time.
$null = Step 'lockTwice' { Test-Lock 'watch' 'watch' $lockWord; Look-At 'again' 'key,letters' $lockWord }
# Its display cannot be prepared after the unlock, twice, and then it can. It fails at its first step here (the file of the displays of before), at once:
# a slow attempt while the pictures go on is not seen, only that the client is not kept waiting for any.
$null = Step 'lockNoDisplay' { Test-Lock 'failed' 'key,places,failed' $lockWord }
# Two monitors: a lock ends their stream, one is offered while it is locked and opened there, although the Host still has the two; and two again after it.
# Host 1.1.123 could not prepare one of two after the unlock (53132347891). The last part leaves one, whatever became of the others.
$null = Step 'lockTwo' { $v = @(Look-At 'both' 'both' $lockWord); $bad = $null; try { $v += Look-At 'bothopen' 'key,places' $lockWord } catch { $bad = $_ }; $v += Look-At 'bothagain' 'again' $lockWord; if ($bad) { throw $bad }; $v }
}
# The service stops under an open lock screen. No helper of it stays, and the PC is not shut afterwards: it is offered again, and opened.
$null = Step 'lockRestart' {
  Lock-It; $env:LOCK_WATCH_MS = '40000'; $looking = Start-Process node -ArgumentList "`"$here\lock-screen.mjs`"", $origin, $control, "`"$Out`"", 'watch', 'restart' -PassThru -WindowStyle Hidden -RedirectStandardOutput (Join-Path $Out 'lock-restart.txt'); $env:LOCK_WATCH_MS = ''
  $were = Wait-For 'the helper' 60 { Get-Helpers }; Start-Sleep 4; Restart-Service MultitapHost -Force
  $null = $looking.WaitForExit(120000); if (-not $looking.HasExited) { Stop-Process -Id $looking.Id -Force; throw 'the viewer of before does not end' }
  for ($i = 0; $i -lt 30 -and (Get-Helpers); $i++) { Start-Sleep 1 }; $stay = Get-Helpers; if ($stay) { throw "helpers left: $($stay -join ', '); before the restart: $($were -join ', ')" }
  $null = Wait-For 'the Host to be back and say it is locked' 90 { $v = Invoke-RestMethod "$control/state"; $v.host.connected -and $v.host.capabilities.consoleRecoveryReason -eq 'windows_session_locked' }
  # As plain text: a line of Get-Content carries its drive and provider, and ConvertTo-Json follows those for minutes until it fails (run 53084403386).
  [ordered]@{ before = @(Get-Content (Join-Path $Out 'lock-restart.txt') | Select-Object -Last 2 | ForEach-Object { "$_" }); after = Look-At 'restarted' $(if ($unlocks) { 'click,places' } else { 'watch' }) $lockWord }
}
# Windows turned the screen off while it was locked: looking at it turns it on again.
# Where nobody is named, no key and no click changes the picture any more after the first.
$whole = if ($unlocks) { 'key,places' } else { 'watch' }
$null = Step 'lockDark' { Test-Lock 'dark' $whole $lockWord { $answer = [IntPtr]::Zero; $null = [Probe.Lock]::SendMessageTimeout([IntPtr]0xffff, 0x112, [IntPtr]0xF170, [IntPtr]2, 2, 3000, [ref]$answer); Start-Sleep 8 } }
# No monitor at all but the Host's own, as with the PCs this is made for.
$real = @(Get-PnpDevice -Class Display -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -notlike 'ROOT\DISPLAY\*' -and $_.Status -eq 'OK' })
$null = Step 'lockNoMonitor' {
  $before = Get-Screens; foreach ($one in $real) { Disable-PnpDevice -InstanceId $one.InstanceId -Confirm:$false }; Start-Sleep 6
  try { $during = Get-Screens; $v = Test-Lock 'nomonitor' $whole $lockWord; [ordered]@{ taken = @($real.FriendlyName); before = $before; during = $during; result = $v } }
  finally { foreach ($one in $real) { Enable-PnpDevice -InstanceId $one.InstanceId -Confirm:$false }; Start-Sleep 4 }
}
# What a VM has besides: the Console while it is locked, for which the Host takes its own displays away, and a start with the name of Proxmox's own display,
# which goes only to an unlocked Windows. The machine's own display here stands in that one's place.
if ($LockVm -and $unlocks) {
  $null = Step 'vmSize' { Test-Lock 'size' 'key,size,places' $lockWord }
  $null = Step 'vmConsole' { Test-Lock 'console' 'console' $lockWord; Look-At 'consoleopen' 'key,places' $lockWord }
  # Nobody signed in at the machine's own screen.
  $null = Step 'vmSignedOut' {
    $away = Away-And-Back {
      $null = Wait-For 'the Host to say that nobody is there' 40 { $c = (Invoke-RestMethod "$control/state").host.capabilities; $c -and $c.interactiveSession -eq $false -and $c.consoleRecoveryReason -ne 'windows_session_locked' }
      [pscustomobject]@{ sessions = @((& query.exe session 2>$null) -replace '\s+', ' '); reason = Get-Reason; refused = Look-At 'signedout' 'refused' '' }
    }
    $null = Wait-For 'the Host to offer the desktop again' 60 { (Invoke-RestMethod "$control/state").host.capabilities.streaming }
    [ordered]@{ sessions = $away.sessions; reason = $away.reason; refused = $away.refused; lockedNow = (Get-Reason) -eq 'windows_session_locked'; after = $(if ((Get-Reason) -eq 'windows_session_locked') { Look-At 'signedback' 'key,places' $lockWord } else { Look-At 'signedback' 'under,key,places' $lockWord }) }
  }
}
# An account without a password. A server's own rules ask for one: they are put aside on this machine first. Where no clock is held over the lock
# screen, Windows signs such an account in again by itself, before anybody looks: then that is what is said here.
if ($unlocks) { $null = Step 'lockNoPassword' {
  $rules = Join-Path $env:TEMP 'rules.inf'; & secedit.exe /export /cfg $rules /areas SECURITYPOLICY /quiet | Out-Null
  $text = (Get-Content -LiteralPath $rules -Raw) -replace 'PasswordComplexity\s*=\s*1', 'PasswordComplexity = 0' -replace 'MinimumPasswordLength\s*=\s*\d+', 'MinimumPasswordLength = 0'; Set-Content -LiteralPath $rules $text -Encoding Unicode
  & secedit.exe /configure /db (Join-Path $env:TEMP 'rules.sdb') /cfg $rules /areas SECURITYPOLICY /quiet | Out-Null; Set-OwnPassword ''
  if (-not [Probe.Lock]::LockWorkStation()) { throw 'Windows did not take the lock' }; $seen = $false; $until = (Get-Date).AddSeconds(8); while ((Get-Date) -lt $until) { if ((Get-Reason) -eq 'windows_session_locked') { $seen = $true }; Start-Sleep -Milliseconds 50 }
  if ((Get-Reason) -ne 'windows_session_locked') { return [ordered]@{ byItself = $true; saidLockedBefore = $seen } }
  [ordered]@{ byItself = $false; result = Look-At 'none' 'key,none' '' }
} }
# With Ctrl+Alt+Del asked for nothing can be opened from afar: a lock ends the stream of one monitor too (Host 1.1.123 left the viewer in front of that
# lock screen), no stream is offered, and no helper is started. The last of them: nothing that a program sends unlocks this machine any more. Windows
# reads that setting again while it is locked, and the Host with each of its reports, one in ten seconds.
if ($unlocks) { $null = Step 'lockSasUnder' { Set-OwnPassword $lockWord; if ((Get-Reason) -eq 'windows_session_locked') { throw 'still locked from before' }; Set-AskForKeys $true; Look-At 'sasunder' 'sas' '' } }
$null = Step 'lockSas' { Lock-It; Set-AskForKeys $true; $null = Wait-For 'the Host to say that nothing can be opened here' 30 { $c = (Invoke-RestMethod "$control/state").host.capabilities; $c -and $c.windowsLocked -ne $true }; Look-At 'sas' 'refused' '' }
# How the server started each of them: a locked Windows never with the name of Proxmox's display, an unlocked VM with it, and two monitors without the marker. The Console is named beside the marker.
if ($LockVm) { $null = Step 'vmStarts' {
  $starts = @((Invoke-RestMethod "$control/state").starts); $told = @($starts | ForEach-Object { "$($_.at.ToString().Substring(11)) locked=$($_.locked) marker=$($_.marker) console=$($_.console) proof=$($_.proof) monitors=$($_.monitors)" })
  $wrong = @($starts | Where-Object { ($_.locked -and ($_.proof -or $_.monitors -ne 1)) -or (-not $_.locked -and -not $_.proof) -or ([bool]$_.marker -ne ($_.monitors -eq 1)) -or ($_.console -ne [bool]$_.marker) }); if ($wrong -or -not @($starts | Where-Object locked)) { throw "started otherwise: $($told -join ' | ')" }; $told
} }
# What the Host wrote down of it: action 200 stage 266. 1, the lock screen came into the picture; 16 to 19, what it told the app; 20, a stream that began there.
$null = Step 'lockRows' {
  $rows = Wait-For 'the Host to have told its record' 60 { ,@((Invoke-RestMethod "$control/state").hostRows | Where-Object { $_.values.action -eq 200 -and $_.values.stage -eq 266 }) }
  $told = @($rows | ForEach-Object { "$($_.time.ToString().Substring(11)) $($_.values | ConvertTo-Json -Compress)" }); $kinds = @($rows | ForEach-Object { [int]$_.values.error } | Sort-Object -Unique)
  foreach ($one in @(1, 16, 20) + @(if ($unlocks) { 17, 18 })) { if ($kinds -notcontains $one) { throw "no row of $one`: $($told -join ' | ')" } }; $missing = @($rows | Where-Object { $_.values.error -eq 19 }).Count
  if ($missing -ne $(if ($unlocks) { 2 } else { 0 })) { throw "$missing displays that did not come, and only 'lockNoDisplay' has two: $($told -join ' | ')" }; $told
}
# Windows is open again before the Host is removed. The lock of 'lockSasUnder' ended a stream, whose displays the Host puts back at an open desktop only, and
# until then the removal leaves its display, driver and certificate (host_removal.hpp, display_restore_pending; 53137950597). Nothing in a stream opens this
# one: Windows goes on asking for Ctrl+Alt+Del at a lock that began so, also with the setting taken back. What is left after this is a fault of the removal.
if ($unlocks) { $null = Step 'lockOver' {
  $kept = Join-Path $env:ProgramData 'Multitap\Host\private\display-v2.state'; $before = [ordered]@{ reason = Get-Reason; toPutBack = Test-Path $kept }; Away-And-Back { Start-Sleep 3 }
  $null = Wait-For 'Windows to be open and the Host to offer it' 60 { $c = (Invoke-RestMethod "$control/state").host.capabilities; $c.streaming -and $c.windowsLocked -ne $true -and $c.consoleRecoveryReason -ne 'windows_session_locked' }
  $null = Wait-For 'the Host to have put the displays back' 60 { -not (Test-Path $kept) }; [ordered]@{ before = $before; now = Get-Reason; screens = Get-Screens }
} }
