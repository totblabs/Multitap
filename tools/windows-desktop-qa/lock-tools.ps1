# What the tests that lock this machine's Windows share (lock-screen.ps1, remove-locked.ps1, both from run.ps1): the lock, the app's part of it
# (lock-screen.mjs), the account's password, and Windows opened again. Never on a machine somebody uses.
Add-Type -Name Lock -Namespace Probe -MemberDefinition '[DllImport("user32", SetLastError=true)] public static extern bool LockWorkStation(); [DllImport("user32")] public static extern IntPtr SendMessageTimeout(IntPtr window, uint message, IntPtr first, IntPtr second, uint flags, uint ms, out IntPtr answer);'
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
$lockWord = 'Pv-lock7'
# Windows is locked and the layout of a stream still waits to be put back: only then a removal meets what the released Hosts failed at.
function Get-LayoutLeft {
  $kept = Join-Path $env:ProgramData 'Multitap\Host\private\display-v2.state'; $now = [ordered]@{ locked = Test-Locked; waits = Test-Path $kept; reason = Get-Reason; displays = Get-Displays }
  if (-not $now.locked -or -not $now.waits) { throw "nothing that a removal could fail at: $($now | ConvertTo-Json -Compress)" }; $now
}
