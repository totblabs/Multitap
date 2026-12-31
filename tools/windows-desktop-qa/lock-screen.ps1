# From run.ps1 (-LockScreen): this machine is a PC without a console (server.mjs, PROBE_PC). Its Windows is locked, and the lock screen is opened
# the way the apps open it: with a password by the places of the keys, by its characters, after a wrong one, without a password, with the real
# display taken away so that only the Host's own is left, with the screen turned off, and with the Host's service restarted under it. After each
# unlock the desktop has to stream at once. The password of the account that runs this is changed: never on a machine somebody uses.
Add-Type -Name Lock -Namespace Probe -MemberDefinition '[DllImport("user32", SetLastError=true)] public static extern bool LockWorkStation(); [DllImport("user32")] public static extern IntPtr SendMessageTimeout(IntPtr window, uint message, IntPtr first, IntPtr second, uint flags, uint ms, out IntPtr answer);'
Get-Process MultitapHostSettings -ErrorAction SilentlyContinue | Stop-Process -Force
# The helper of the lock screen, by its command line; none may be left when nobody looks.
function Get-Helpers { @(Get-CimInstance Win32_Process -Filter "Name='MultitapHost.exe'" | Where-Object CommandLine -like '*--lock-console-v1*' | ForEach-Object { "$($_.ProcessId) session $($_.SessionId)" }) }
function Get-Reason { (Invoke-RestMethod "$control/state").host.capabilities.consoleRecoveryReason }
# Another process each time: this one keeps the screens it saw first. Encoded, or its quotes are lost on the way.
$askScreens = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes('Add-Type -AssemblyName System.Windows.Forms; [Windows.Forms.Screen]::AllScreens | ForEach-Object { "$($_.DeviceName) $($_.Bounds.Width)x$($_.Bounds.Height)$(if ($_.Primary) { '' primary'' })" }'))
function Get-Screens { @(& powershell.exe -NoProfile -EncodedCommand $askScreens 2>$null) }
function Set-OwnPassword([string]$word) {
  if ($word) { Set-LocalUser -Name $env:USERNAME -Password (ConvertTo-SecureString $word -AsPlainText -Force) }
  else { & net.exe user $env:USERNAME '""' | Out-Null; if ($LASTEXITCODE) { throw "no empty password here: $LASTEXITCODE" } }
}
# The server opens at most six Consoles a minute for one account (console-relay.mjs): this waits for its turn.
$script:turns = @()
function Wait-Turn { while (@($script:turns | Where-Object { $_ -gt (Get-Date).AddSeconds(-62) }).Count -ge 5) { Start-Sleep 1 }; $script:turns += Get-Date }
# The lock screen of GitHub's Windows Server 2022 names nobody to sign in as, with or without Multitap: there is nowhere to type a password. What can be
# looked at there is the picture, a key, a click, the restart and the refusal; it stays locked from the first step on.
$unlocks = [Environment]::OSVersion.Version.Build -ge 26000
# Locks, looks with lock-screen.mjs, and says what the list said meanwhile.
function Test-Lock([string]$name, [string]$how, [string]$word, [scriptblock]$between) {
  $was = Get-Reason; if ($unlocks -and $was -eq 'windows_session_locked') { throw 'still locked from before' }
  $null = Invoke-RestMethod -Method Post "$control/lock"; if (-not [Probe.Lock]::LockWorkStation()) { throw 'Windows did not take the lock' }
  $null = Wait-For 'the Host to say it is locked' 30 { (Get-Reason) -eq 'windows_session_locked' }
  if ($between) { & $between }
  Wait-Turn; $env:LOCK_PASSWORD = $word; & node (Join-Path $here 'lock-screen.mjs') $origin $control $Out $how $name | Write-Host; $code = $LASTEXITCODE; $env:LOCK_PASSWORD = ''
  $left = $null; for ($i = 0; $i -lt 20; $i++) { $left = Get-Helpers; if (-not $left) { break }; Start-Sleep -Milliseconds 500 }
  $told = Get-Content -LiteralPath (Join-Path $Out "lock-$name.json") -Raw -Encoding UTF8 | ConvertFrom-Json
  if ($code) { throw "$name`: exit $code $($told.steps[-1] | ConvertTo-Json -Compress -Depth 6)" }; if ($left) { throw "$name`: helpers left: $($left -join ', ')" }
  [ordered]@{ steps = @($told.steps | ForEach-Object { "$($_.ms) $($_.what) $($_.value | ConvertTo-Json -Compress -Depth 6)" }); list = @(Invoke-RestMethod "$control/lock" | ForEach-Object { $_ } | ForEach-Object { "$($_.ms) $($_.reason) offered $($_.offered) open $($_.open)" }) }
}
# Windows 10 and 11 lock without Ctrl+Alt+Del and a server asks for it, so this machine is made like the PCs this is for.
function Set-AskForKeys([bool]$ask) { Set-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\System' DisableCAD ([int](-not $ask)) -Type DWord }
$asks = @('SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\System', 'SOFTWARE\Microsoft\Windows NT\CurrentVersion\Winlogon' | ForEach-Object { "$((Get-ItemProperty "HKLM:\$_").DisableCAD)" }) -join ' / '
$lockWord = 'Pv-lock7'
$null = Step 'lockSetup' { Set-OwnPassword $lockWord; Set-AskForKeys $false; [ordered]@{ user = $env:USERNAME; disableCADWas = $asks; reason = Get-Reason; screens = Get-Screens; helpers = @(Get-Helpers).Count } }
$null = Step 'lockUnlocked' { $env:LOCK_PASSWORD = ''; $v = Invoke-RestMethod "$control/state"; if ($v.host.capabilities.consoleRecoveryReason -eq 'windows_session_locked') { throw 'locked before anything' }; $v.host.capabilities.consoleRecoveryReason }
if (-not $unlocks) { $null = Step 'lockLook' { Test-Lock 'look' 'key,watch' $lockWord } }
if ($unlocks) {
$null = Step 'lockPlaces' { Test-Lock 'places' 'key,places,stream' $lockWord }
$null = Step 'lockWrong' { Test-Lock 'wrong' 'click,wrong,letters,stream' $lockWord }
# Only looked at and left: it stays locked, and is opened a second time.
$null = Step 'lockTwice' { Test-Lock 'watch' 'watch' $lockWord; Wait-Turn; $env:LOCK_PASSWORD = $lockWord; & node (Join-Path $here 'lock-screen.mjs') $origin $control $Out 'key,letters,stream' 'again' | Write-Host; if ($LASTEXITCODE) { throw "the second time: exit $LASTEXITCODE" } }
}
# The service stops under an open lock screen: the page's connection ends, no helper stays, and after the start it opens again.
$null = Step 'lockRestart' {
  $null = [Probe.Lock]::LockWorkStation(); $null = Wait-For 'the lock' 30 { (Get-Reason) -eq 'windows_session_locked' }; $env:LOCK_PASSWORD = $lockWord
  Wait-Turn; $looking = Start-Process node -ArgumentList "`"$here\lock-screen.mjs`"", $origin, $control, "`"$Out`"", 'watch', 'restart' -PassThru -WindowStyle Hidden; $null = Wait-For 'the helper' 20 { Get-Helpers }
  Restart-Service MultitapHost -Force; $null = $looking.WaitForExit(30000); $stay = Get-Helpers; if ($stay) { Start-Sleep 5; $stay = Get-Helpers }; if ($stay) { throw "helpers left: $($stay -join ', ')" }
  $null = Wait-For 'the Host to be back and say it is locked' 90 { $v = Invoke-RestMethod "$control/state"; $v.host.connected -and $v.host.capabilities.consoleRecoveryReason -eq 'windows_session_locked' }
  Wait-Turn; & node (Join-Path $here 'lock-screen.mjs') $origin $control $Out $(if ($unlocks) { 'click,places,stream' } else { 'watch' }) 'restarted' | Write-Host; if ($LASTEXITCODE) { throw "after the restart: exit $LASTEXITCODE" }; "looking exit $($looking.ExitCode)"
}
# Windows turned the screen off while it was locked: looking at it turns it on again.
# Where nobody is named, no key and no click changes the picture any more after the first.
$whole = if ($unlocks) { 'key,places,stream' } else { 'watch' }
$null = Step 'lockDark' { Test-Lock 'dark' $whole $lockWord { $answer = [IntPtr]::Zero; $null = [Probe.Lock]::SendMessageTimeout([IntPtr]0xffff, 0x112, [IntPtr]0xF170, [IntPtr]2, 2, 3000, [ref]$answer); Start-Sleep 8 } }
# No monitor at all but the Host's own, as with the PCs this is made for.
$real = @(Get-PnpDevice -Class Display -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -notlike 'ROOT\DISPLAY\*' -and $_.Status -eq 'OK' })
$null = Step 'lockNoMonitor' {
  $before = Get-Screens; foreach ($one in $real) { Disable-PnpDevice -InstanceId $one.InstanceId -Confirm:$false }; Start-Sleep 6
  try { $during = Get-Screens; $v = Test-Lock 'nomonitor' $whole $lockWord; [ordered]@{ taken = @($real.FriendlyName); before = $before; during = $during; result = $v } }
  finally { foreach ($one in $real) { Enable-PnpDevice -InstanceId $one.InstanceId -Confirm:$false }; Start-Sleep 4 }
}
# An account without a password. A server's own rules ask for one: they are put aside on this machine first. Where no clock is held over the lock
# screen, Windows signs such an account in again by itself, before anybody looks: then that is what is said here.
if ($unlocks) { $null = Step 'lockNoPassword' {
  $rules = Join-Path $env:TEMP 'rules.inf'; & secedit.exe /export /cfg $rules /areas SECURITYPOLICY /quiet | Out-Null
  $text = (Get-Content -LiteralPath $rules -Raw) -replace 'PasswordComplexity\s*=\s*1', 'PasswordComplexity = 0' -replace 'MinimumPasswordLength\s*=\s*\d+', 'MinimumPasswordLength = 0'; Set-Content -LiteralPath $rules $text -Encoding Unicode
  & secedit.exe /configure /db (Join-Path $env:TEMP 'rules.sdb') /cfg $rules /areas SECURITYPOLICY /quiet | Out-Null; Set-OwnPassword ''
  $null = Invoke-RestMethod -Method Post "$control/lock"; if (-not [Probe.Lock]::LockWorkStation()) { throw 'Windows did not take the lock' }
  $null = Wait-For 'the Host to say it was locked' 30 { $l = @(Invoke-RestMethod "$control/lock" | ForEach-Object { $_ }); if (@($l | Where-Object reason -eq 'windows_session_locked').Count) { ,$l } }
  Start-Sleep 4; $list = @(Invoke-RestMethod "$control/lock" | ForEach-Object { $_ } | ForEach-Object { "$($_.ms) $($_.reason) offered $($_.offered)" })
  if ((Get-Reason) -ne 'windows_session_locked') { return [ordered]@{ byItself = $true; list = $list } }
  Wait-Turn; $env:LOCK_PASSWORD = ''; & node (Join-Path $here 'lock-screen.mjs') $origin $control $Out 'key,none,stream' 'none' | Write-Host; if ($LASTEXITCODE) { throw "exit $LASTEXITCODE" }; [ordered]@{ byItself = $false; list = $list }
} }
# With Ctrl+Alt+Del asked for: refused and said so, and no helper is started. The last of them: Windows reads that setting again while it is locked,
# and then nothing that a program sends unlocks this machine any more.
$null = Step 'lockSas' { if ($unlocks) { Set-OwnPassword $lockWord }; Test-Lock 'sas' 'refused' '' { Set-AskForKeys $true } }
# What the Host wrote down of it: action 310, opened (1), refused (2), ended (3).
$null = Step 'lockRows' {
  # The last of them is the refusal; the Host tells its record a little later.
  $null = Wait-For 'the Host to have told its record' 60 { @((Invoke-RestMethod "$control/state").hostRows | Where-Object { $_.values.action -eq 310 -and $_.values.stage -eq 2 }).Count }
  $rows = @((Invoke-RestMethod "$control/state").hostRows | Where-Object { $_.values.action -eq 310 } | ForEach-Object { "stage $($_.values.stage) error $($_.values.error) cause $($_.values.cause) $($_.values.kib) KiB opened $($_.values.readyMs) ms open $($_.values.runSeconds) s" })
  if (-not @($rows -match '^stage 1').Count -or -not @($rows -match $(if ($unlocks) { '^stage 3 error 1 ' } else { '^stage 3 error 0 ' })).Count) { throw "rows: $($rows -join ' | ')" }; if (-not @($rows -match '^stage 2 error 4').Count) { throw "no refusal: $($rows -join ' | ')" }; $rows
}
