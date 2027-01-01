# The Host on a Windows that never had it (a machine made for this, thrown away afterwards): the installer a person
# downloads, the finishing step of Host settings, the connection request and its approval, a real stream, an update
# under a running stream (-From, asked for at the server as an administrator does when -Catalog names that release's multitap-release-input.json), the Windows app against this Host (-App), automatic sign-in with a new Windows password (sign-in.ps1), a shared folder, printing and files dragged onto the desktop and from it through both (-Devices; drags opens a second session of this Windows and has to be the last one named) and the removal. -Before: an earlier Host is
# installed and removed first. -RemoveLocked: removals while Windows is locked and one with Windows open instead (remove-locked.ps1).
#   $env:MULTITAP_THROWAWAY_MACHINE = 'yes'; run.ps1 -Installer <MultitapHost-x.y.z.exe> -Out <folder> [-From <an earlier MultitapHost-x.y.z.exe>] [-App <Multitap-x.y.z.exe> [-AppRounds n | -Devices folders,printing,drops,drags]] [-Before <an earlier MultitapHost-x.y.z.exe>] [-SoakMinutes n] [-Seed n] [-SoakOnly <names of actions>] [-RemoveAfter seconds] [-Stops rounds [-StopsHeap] [-StopsMinutes minutes of use before each]] [-Speaker hear,off,life,idle,load [-SpeakerPc]] [-RemoveLocked [-LockVm]]
# Writes <Out>\result.json (one row for each step) and pictures of the screen. Never run it on a machine somebody uses:
# it installs a display driver and, with the Host's own consent step, the certificate that driver is signed with.
param([Parameter(Mandatory)][string]$Installer, [Parameter(Mandatory)][string]$Out, [string]$From = '', [string]$Catalog = '', [ValidateSet('console', 'app', 'auto')][string]$Via = 'console', [string]$App = '', [int]$AppRounds = 0, [string]$Before = '', [string]$Browsers = '', [string]$Phone = '', [string]$PhoneGames = '', [string]$PhoneApi = '34', [string]$PhoneGpu = 'swangle_indirect', [string]$KeyEater = '', [int]$SoakMinutes = 0, [int]$Seed = 1, [string]$SoakOnly = '', [int]$RemoveAfter = 0, [int]$Stops = 0, [switch]$StopsHeap, [double]$StopsMinutes = 0, [ValidatePattern('^((folders|printing|defaults|drops|drags)(,(folders|printing|defaults|drops|drags))*)?$')][string]$Devices = '', [switch]$LockScreen, [switch]$LockVm, [switch]$RemoveLocked, [ValidatePattern('^(sizes|(hear|off|life|idle|load)(,(hear|off|life|idle|load))*)?$')][string]$Speaker = '', [switch]$SpeakerPc)
$ErrorActionPreference = 'Stop'
# GitHub starts this below normal priority, and what it starts inherits that: not what a person gets.
(Get-Process -Id $PID).PriorityClass = 'Normal'
if ($env:MULTITAP_THROWAWAY_MACHINE -ne 'yes') { throw 'Set MULTITAP_THROWAWAY_MACHINE=yes on a machine made for this.' }
if ($Browsers -and ($Devices -or $From)) { throw '-Browsers belongs to the plain run: not with -Devices or -From' }
# -Phone: the released Android app in Android's emulator, and through it games.json's games and Edge (../whole-chain-qa/chain.mjs), instead of the plain run's other streams.
if ($Phone) { if ($Browsers -or $Devices -or $From -or $App -or $LockScreen) { throw '-Phone stands alone' }; $Phone = (Resolve-Path $Phone).Path; $PhoneGames = (Resolve-Path $PhoneGames).Path; if ($KeyEater) { $KeyEater = (Resolve-Path $KeyEater).Path } }
if ($LockVm -and -not $LockScreen -and -not $RemoveLocked) { throw '-LockVm belongs to -LockScreen or -RemoveLocked' }
if ($RemoveLocked -and ($Browsers -or $Devices -or $From -or $App -or $LockScreen -or $Speaker -or $Phone -or $SoakMinutes -or $Stops)) { throw '-RemoveLocked goes with -Before and -LockVm only' }
# These run other streams than the plain run's.
$special = $Devices -or $Phone -or $LockScreen -or $Speaker -or $RemoveLocked
$here = $PSScriptRoot; New-Item -ItemType Directory -Force $Out | Out-Null; $Out = (Resolve-Path $Out).Path; $Installer = (Resolve-Path $Installer).Path; if ($From) { $From = (Resolve-Path $From).Path }; if ($Before) { $Before = (Resolve-Path $Before).Path }; $appInstaller = if ($App) { (Resolve-Path $App).Path }
# A notification of Windows would lie on the test picture. The one about a program that starts with Windows comes from Windows itself and
# has its own switch; the notification service reads them when it starts.
$toasts = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\PushNotifications'; if (-not (Test-Path $toasts)) { New-Item $toasts -Force | Out-Null }; New-ItemProperty $toasts ToastEnabled -Value 0 -PropertyType DWord -Force | Out-Null
$startup = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Notifications\Settings\Windows.SystemToast.StartupApp'; if (-not (Test-Path $startup)) { New-Item $startup -Force | Out-Null }; New-ItemProperty $startup Enabled -Value 0 -PropertyType DWord -Force | Out-Null
Get-Service WpnUserService* -ErrorAction SilentlyContinue | Restart-Service -Force -ErrorAction SilentlyContinue
$origin = 'http://127.0.0.1:8080'; $control = 'http://127.0.0.1:8181'
$bin = Join-Path $env:ProgramFiles 'Multitap\Host\bin'
. (Join-Path $here 'steps.ps1')
# What Host settings itself does for every button: one JSON request on the Host program's standard input.
function Invoke-Host([hashtable]$request, [int]$seconds = 300) {
  $start = New-Object Diagnostics.ProcessStartInfo (Join-Path $bin 'MultitapHost.exe'), '--settings-rpc-stdin'
  $start.UseShellExecute = $false; $start.RedirectStandardInput = $true; $start.RedirectStandardOutput = $true; $start.CreateNoWindow = $true; $start.StandardOutputEncoding = [Text.Encoding]::UTF8
  $start.EnvironmentVariables['MULTITAP_LANG'] = 'en'
  $process = [Diagnostics.Process]::Start($start); $reply = $process.StandardOutput.ReadToEndAsync()
  $bytes = [Text.Encoding]::UTF8.GetBytes(($request | ConvertTo-Json -Compress -Depth 5)); $process.StandardInput.BaseStream.Write($bytes, 0, $bytes.Length); $process.StandardInput.Close()
  if (-not $process.WaitForExit($seconds * 1000)) { $process.Kill(); throw "$($request.action): no answer within $seconds s" }
  $answer = $reply.Result.Trim() -split "`n" | Select-Object -Last 1 | ConvertFrom-Json
  if (-not $answer.ok) { throw "$($request.action): $($answer | ConvertTo-Json -Compress -Depth 6)" }
  $answer
}

# As a person does it: the downloaded file, started without any switch. No question is answered for it.
function Install-Host([string]$file) {
  $setup = Start-Process $file -PassThru
  if (-not $setup.WaitForExit(600000)) { Save-Screen 'install-waiting'; $setup.Kill(); throw 'the installer did not end within 10 minutes' }
  if ($setup.ExitCode -ne 0) { throw "exit code $($setup.ExitCode)" }
  $service = Wait-For 'the Host service' 30 { Get-Service MultitapHost | Where-Object Status -eq Running }
  [ordered]@{ exit = $setup.ExitCode; service = "$($service.Status)"; version = (Get-Item (Join-Path $bin 'MultitapHost.exe')).VersionInfo.ProductVersion }
}
# The installed product a shortcut of Windows Installer names; empty for any other file.
Add-Type -Namespace Probe -Name Links -MemberDefinition '[DllImport("msi.dll", CharSet = CharSet.Unicode)] static extern int MsiGetShortcutTargetW(string link, System.Text.StringBuilder product, System.Text.StringBuilder feature, System.Text.StringBuilder component); public static string Product(string link) { var product = new System.Text.StringBuilder(39); return MsiGetShortcutTargetW(link, product, null, null) == 0 ? product.ToString() : ""; }'
# Host settings opens by itself after the installation. One click: it asks whether the driver's signature is trusted.
function Open-Settings { $script:settings = Wait-For 'Host settings to open by itself' 40 { Get-Process MultitapHostSettings | Where-Object MainWindowHandle -ne 0 }; $settings.MainWindowTitle }
function Finish-Host {
  $v = (Invoke-Host @{ action = 'prerequisiteStatus' }).prerequisites; if ($v.display.state -eq 'ready' -and $v.winfsp.installed) { return [ordered]@{ already = $v } }
  $null = Click-Words $settings.Id '^Trust and install$' 40; $at = Get-Date
  $done = Wait-For 'the driver and WinFsp' 240 { $v = (Invoke-Host @{ action = 'prerequisiteStatus' }).prerequisites; if ($v.display.state -eq 'ready' -and $v.winfsp.installed) { $v } }
  [ordered]@{ seconds = [int]((Get-Date) - $at).TotalSeconds; now = $done }
}
# Whether Windows is locked, asked of Windows itself: the Host is gone in the end.
Add-Type -Namespace Probe -Name Session -MemberDefinition '[DllImport("wtsapi32.dll")] static extern bool WTSQuerySessionInformationW(IntPtr server, int session, int what, out IntPtr data, out int length); [DllImport("wtsapi32.dll")] static extern void WTSFreeMemory(IntPtr data);
  // WTSSessionInfoEx, level 1: the session, its state and its flags, 0 locked and 1 open.
  public static int Flags(int session) { IntPtr data; int length; if (!WTSQuerySessionInformationW(IntPtr.Zero, session, 25, out data, out length)) throw new System.ComponentModel.Win32Exception(); try { return System.Runtime.InteropServices.Marshal.ReadInt32(data) == 1 ? System.Runtime.InteropServices.Marshal.ReadInt32(data, 16) : -1; } finally { WTSFreeMemory(data); } }'
function Test-Locked { $flags = [Probe.Session]::Flags((Get-Process -Id $PID).SessionId); if ($flags -notin 0, 1) { throw "Windows does not say whether it is locked: $flags" }; $flags -eq 0 }
# The displays that are on, as Windows has them now: 'DISPLAY1 1024x768 at 0,0 first'.
function Get-Displays { @((& powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $here 'layout.ps1') read | Select-Object -First 1 | ConvertFrom-Json).displays) }
# The machine's own display in another size than it has, kept by Windows as the choice in its settings is. Gives back that size.
Add-Type -Namespace Probe -Name Display -MemberDefinition '[StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct Mode { [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string Name; public short Spec, Driver, Size, Extra; public int Fields, X, Y, Orientation, Fixed; public short Color, Duplex, YRes, TrueType, Collate; [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string Form; public short LogPixels; public int Bits, Width, Height, Flags, Frequency, A, B, C, D, E, F, PanX, PanY; }
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern bool EnumDisplaySettingsW(string device, int mode, ref Mode value); [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int ChangeDisplaySettingsW(ref Mode value, int flags);
  public static string Other() {
    var now = new Mode(); now.Size = (short)Marshal.SizeOf(typeof(Mode)); if (!EnumDisplaySettingsW(null, -1, ref now)) return "no mode"; var said = new System.Text.StringBuilder();
    for (int i = 0; ; i++) { var m = new Mode(); m.Size = now.Size; if (!EnumDisplaySettingsW(null, i, ref m)) return "no other size: " + said; if (m.Bits != now.Bits || m.Width < 1100 || m.Width > 1500 || m.Width == now.Width || m.Height < 700) continue;
      m.Fields = 0x180000; int code = ChangeDisplaySettingsW(ref m, 1); if (code == 0) return m.Width + "x" + m.Height; said.Append(m.Width + "x" + m.Height + " " + code + ", "); } }'
function Set-OwnSize { $size = [Probe.Display]::Other(); if ($size -notmatch '^\d+x\d+$') { throw $size }; Start-Sleep 3; $shown = @(Get-Displays); if ($shown.Count -ne 1 -or "$shown" -notlike "* $size at 0,0 first") { throw "asked for $size`: $($shown -join ', ')" }; $size }
# What "Uninstall" in Windows settings runs, and what it leaves. WinFsp, which other programs may use, stays.
function Remove-Host([string]$log) {
  $entry = @(Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\*', 'HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\*' -ErrorAction SilentlyContinue | Where-Object DisplayName -like 'Multitap*Host*')
  if ($entry.Count -ne 1) { throw "$($entry.Count) entries: $($entry.DisplayName -join ', ')" }
  # What the cleanup looks at first: is a display layout still to be put back, and which programs run.
  $private = Join-Path $env:ProgramData 'Multitap\Host\private'
  $look = { [ordered]@{ programs = @(Get-CimInstance Win32_Process -Filter "Name like 'Multitap%'" | ForEach-Object { "$($_.ProcessId) session $($_.SessionId) $($_.CommandLine -replace '^"[^"]*\\', '') [$($_.ExecutablePath)]" })
    records = @(Get-ChildItem $private -File -ErrorAction SilentlyContinue | ForEach-Object { $phase = try { (Get-Content -LiteralPath $_.FullName -Raw | ConvertFrom-Json).phase } catch { 'not read' }; "$($_.Name): $phase" }) } }
  $before = & $look; $locked = Test-Locked
  $at = Get-Date; $p = Start-Process msiexec.exe -ArgumentList '/x', $entry[0].PSChildName, '/passive', '/norestart', '/l*v', "`"$Out\$log`"" -PassThru; if (-not $p.WaitForExit(300000)) { $p.Kill(); throw 'not within 5 minutes' }
  # How long the removal took, and apart from it what this looking around took.
  $took = [int]((Get-Date) - $at).TotalSeconds
  $left = [ordered]@{}; $service = Get-Service MultitapHost -ErrorAction SilentlyContinue; if ($service) { $left.service = "$($service.Status)" }
  # (Asked for a folder that is not there, PowerShell 5 looks for its name through the whole of Program Files: 28 s, and 150 s while Windows is locked.)
  $folder = Join-Path $env:ProgramFiles 'Multitap'; $files = if (Test-Path $folder) { @(Get-ChildItem $folder -Recurse -File -ErrorAction SilentlyContinue | Where-Object { $_.FullName -notlike '*\Multitap\Client\*' }) }; if ($files) { $left.files = @($files | Select-Object -First 5 -ExpandProperty FullName) }
  $nodes = @(Get-PnpDevice -Class Display -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -like 'ROOT\DISPLAY\*' }); if ($nodes) { $left.displays = @($nodes.InstanceId) }
  $certificates = @('Root', 'TrustedPublisher' | Where-Object { Test-Path "Cert:\LocalMachine\$_\37E100B2B382866FA7CE04EE33FE53DF53AEDC6D" }); if ($certificates) { $left.certificate = $certificates }
  $packages = @((& pnputil.exe /enum-drivers) -match 'sunshinevirtualdisplaydriver\.inf'); if ($packages) { $left.driver = $packages.Count }
  $printers = @(Get-Printer -ErrorAction SilentlyContinue | Where-Object Name -like 'Multitap*') + @(Get-PrinterPort -ErrorAction SilentlyContinue | Where-Object Name -like 'Multitap*'); if ($printers) { $left.printers = @($printers.Name) }
  $programs = @(Get-Process Multitap* -ErrorAction SilentlyContinue); if ($programs) { $left.programs = @($programs.ProcessName) }
  # Windows and the Host's own programs may need a moment more; only what is left then counts.
  Start-Sleep 5; $still = @(Get-CimInstance Win32_Process -Filter "Name like 'Multitap%'" | ForEach-Object { "$($_.ProcessId) session $($_.SessionId) $($_.CommandLine -replace '^"[^"]*\\', '') [$($_.ExecutablePath)]" }); if ($still) { $left.programs = $still } elseif ($left.Contains('programs')) { $left.Remove('programs') }
  $events = @(Get-ChildItem (Join-Path $env:ProgramData 'Multitap') -Recurse -Filter 'events*.jsonl' -ErrorAction SilentlyContinue | Sort-Object LastWriteTime | ForEach-Object { [IO.File]::ReadAllLines($_.FullName) })
  # The last rows, and every start and slow display of the hours before them.
  @($events | Select-Object -SkipLast 400 | Where-Object { $_ -match '"action":202\b|"action":200\b.*"stage":10\b|"stage":10\b.*"action":200\b' }) + @($events | Select-Object -Last 400) | Set-Content (Join-Path $Out "$log.events.jsonl") -Encoding UTF8
  $cleanup = "$($events -match '"action":285' | Select-Object -Last 1)"; $after = & $look
  [ordered]@{ exit = $p.ExitCode; locked = $locked; seconds = $took; looked = [int]((Get-Date) - $at).TotalSeconds - $took; left = $left; cleanup = $cleanup; before = $before; after = $after }
}

$os = Get-CimInstance Win32_OperatingSystem
$session = (Get-Process -Id $PID).SessionId
$windows = [ordered]@{ name = $os.Caption; build = $os.Version; session = $session; interactive = [Environment]::UserInteractive
  sessions = @((& query.exe session 2>$null) -replace '\s+', ' '); display = @(Get-CimInstance Win32_VideoController | ForEach-Object { "$($_.Name) $($_.CurrentHorizontalResolution)x$($_.CurrentVerticalResolution)" })
  screens = @([Windows.Forms.Screen]::AllScreens | ForEach-Object { "$($_.DeviceName) $($_.Bounds.Width)x$($_.Bounds.Height)" }); model = (Get-CimInstance Win32_ComputerSystem).Model
  # GitHub's images run with test signing on: a driver Windows would refuse elsewhere could pass here.
  testSigning = [bool](@(& bcdedit.exe /enum '{current}' 2>$null) -match '^testsigning\s+Yes')
  uac = (Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\System').EnableLUA }
$windows | ConvertTo-Json -Depth 4 | Write-Host
$uuid = (Get-CimInstance Win32_ComputerSystemProduct).UUID.ToLowerInvariant()

# The server offers the Host's update as the published one does: the release's own entry, with its signature.
$env:PROBE_DOWNLOADS = ''; $offered = $null
if ($From -and $Catalog) {
  $offered = @(Get-Content -LiteralPath $Catalog -Raw -Encoding UTF8 | ConvertFrom-Json | ForEach-Object { $_ } | Where-Object { $_.product -eq 'host' -and $_.filename -eq (Split-Path -Leaf $Installer) }); if ($offered.Count -ne 1) { throw "$($offered.Count) entries for $Installer" }
  $env:PROBE_DOWNLOADS = (New-Item -ItemType Directory -Force (Join-Path $env:TEMP 'multitap-offered')).FullName; Copy-Item -LiteralPath $Installer $env:PROBE_DOWNLOADS
  [IO.File]::WriteAllText((Join-Path $env:PROBE_DOWNLOADS 'releases.json'), (ConvertTo-Json @($offered) -Depth 5))
}
# -LockScreen and -RemoveLocked: this machine is approved as a PC (lock-screen.ps1, remove-locked.ps1); with -LockVm it is a VM of a made-up Proxmox that names its own display.
$env:PROBE_PC = if ((($LockScreen -or $RemoveLocked) -and -not $LockVm) -or $SpeakerPc) { '1' } else { '' }; $env:PROBE_CONSOLE = if ($LockVm) { '1' } else { '' }
$env:PROBE_DEVICES = $Devices; $env:PROBE_CLIENT_RELAY = if ($Phone) { '10.0.2.2' } else { '' }; $broker = Start-Process node -ArgumentList (@("`"$here\server.mjs`"", $origin, $uuid, ([Uri]$control).Port) + @(if ($App) { 'line' })) -RedirectStandardOutput (Join-Path $Out 'server.log') -RedirectStandardError (Join-Path $Out 'server-errors.log') -PassThru -WindowStyle Hidden
$broker.PriorityClass = 'High'
# A helper that has ended leaves its number to any other program, and then the end of this script would stop that one (2026-12-27: a part of
# Windows, which refused). With its handle open the number stays its own.
function Hold($process) { $null = $process.Handle; $process }
$null = Hold $broker
$screen = $null; $sampler = $null; $waiting = $null; $loads = $null
try {
  $null = Step 'server' { (Wait-For 'the server' 30 { Invoke-RestMethod "$origin/healthz" }).version }
  # What an earlier version left behind when it was removed must not stay either (the last step looks).
  if ($Before -and -not $RemoveLocked) {
    $null = Step 'earlierInstall' { Install-Host $Before }; $null = Step 'earlierWindow' { Open-Settings }; $null = Step 'earlierFinish' { Finish-Host }
    Get-Process MultitapHostSettings -ErrorAction SilentlyContinue | Stop-Process -Force
    $null = Step 'earlierRemove' { Remove-Host 'earlier-remove.log' }
  }
  # The machine's own display in a size nobody would give it by chance, before any Host is here (remove-locked.ps1 looks for it again).
  if ($RemoveLocked) { $ownSize = ''; $null = Step 'ownSize' { $script:ownSize = Set-OwnSize; [ordered]@{ size = $ownSize; displays = Get-Displays } } }
  $installed = Step 'install' {
    Install-Host $(if ($From) { $From } elseif ($RemoveLocked -and $Before) { $Before } else { $Installer })
  }
  if ($installed) {
    $null = Step 'needs' { (Invoke-Host @{ action = 'prerequisiteStatus' }).prerequisites }
    $null = Step 'settingsWindow' { Open-Settings }
    $finished = Step 'finish' {
      Finish-Host
    }
    Start-Sleep 5; Save-Screen 'after-finish'
    if (-not $finished) {
      $null = Step 'displayDriver' { (Invoke-Host @{ action = 'installNativeDisplay'; confirmed = $true; trustConfirmed = $true }).nativeDisplay }
      $null = Step 'winfsp' { (Invoke-Host @{ action = 'installWinfsp'; confirmed = $true }).winfsp }
    }
    $null = Step 'check' {
      $file = Join-Path $Out 'host-check.json'; & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $here '..\release\host-fresh-install-check.ps1') -Out $file | Out-Null; $code = $LASTEXITCODE
      $rows = (Get-Content -LiteralPath $file -Raw -Encoding UTF8 | ConvertFrom-Json).checks; $bad = @($rows | Where-Object { $_.required -and $_.state -ne 'ok' } | ForEach-Object { "$($_.id)=$($_.state)" })
      if ($code) { throw "exit $code`: $($bad -join ', ')" }; "$(@($rows).Count) items"
    }
    $null = Step 'request' { (Invoke-Host @{ action = 'requestConnection'; origin = $origin; httpConsentOrigin = $origin }).connectionRequest }
    $null = Step 'approve' {
      $until = (Get-Date).AddSeconds(30)
      while ($true) {
        $v = Invoke-RestMethod -Method Post "$control/approve"; if ($v.step -eq 'approve' -and $v.status -eq 200) { $v; break }
        if ((Get-Date) -gt $until) { throw "the server did not take it: $($v | ConvertTo-Json -Compress -Depth 6)" }; Start-Sleep 1
      }
    }
    $connected = Step 'host' { $state = Wait-For 'the Host at the server' 60 { $v = Invoke-RestMethod "$control/state"; if ($v.host.connected -and $v.host.capabilities.streaming) { $v } }; [ordered]@{ version = $state.host.version; monitors = @($state.host.capabilities.monitors).Count; capabilities = @($state.host.capabilities.PSObject.Properties).Count } }
    if (-not $connected) { (Invoke-RestMethod "$control/state" | ConvertTo-Json -Depth 8) | Set-Content (Join-Path $Out 'state.json') }
    $screen = Hold (Start-Process powershell.exe -ArgumentList '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$here\screen.ps1`"", '-Out', "`"$Out`"" -PassThru -WindowStyle Hidden -RedirectStandardError (Join-Path $Out 'screen-errors.txt'))
    & (Join-Path $here 'above.ps1') -Out $Out -Register
    # wake-relay-v1 (a Host from 1.1.99 on): the server here sends no wake packet itself, as a Docker install. The real Host names its
    # network, and sends the packets for a made-up PC that is off when an administrator starts it (server.mjs /wake).
    # The version is read from the installed program. (A step gives back only whether it passed, so the version was
    # never in $connected or $installed: read from there the comparison was false and this step was left out without
    # a word, then it stopped the whole run on an empty text; 2026-12-25.)
    $hostVersion = [version]("$((Get-Item (Join-Path $bin 'MultitapHost.exe')).VersionInfo.ProductVersion)" -replace '[^0-9.].*$', '')
    if ($LockScreen) { if ($connected) { $env:HOST_VERSION = "$hostVersion"; . (Join-Path $here 'lock-screen.ps1') } }
    if ($Speaker) { if ($connected) { . (Join-Path $here 'speaker.ps1') } }
    if ($RemoveLocked) { if ($connected) { $env:HOST_VERSION = "$hostVersion"; . (Join-Path $here 'remove-locked.ps1') } }
    if ($connected -and -not $From -and -not $LockScreen -and -not $Speaker -and -not $RemoveLocked -and $hostVersion -ge [version]'1.1.99') { $null = Step 'wake' {
      $until = (Get-Date).AddSeconds(60)
      while ($true) {
        $v = Invoke-RestMethod -Method Post "$control/wake"; if ($v.step -eq 'wake') { break }
        if ((Get-Date) -gt $until) { throw "the Host named no network: $($v | ConvertTo-Json -Compress -Depth 6)" }; Start-Sleep 2
      }
      if ($v.listed.wakeSender -ne 'host' -or $v.status -ne 'running' -or @($v.audit) -notcontains "pc_wake_sent:pc-5a5a5a5a-0000-4000-8000-000000000001:host:pve-60000") { throw "the Host did not send: $($v | ConvertTo-Json -Compress -Depth 6)" }
      [ordered]@{ networks = $v.networks; sender = $v.listed.wakeSender; status = $v.status; listeners = $v.listeners; heard = $v.heard }
    } }
    # The tests of folders and printing stream through the app only.
    if (-not $special) { $null = Step 'stream' {
      $env:HOST_VERSION = (Get-Item (Join-Path $bin 'MultitapHost.exe')).VersionInfo.ProductVersion
      & node (Join-Path $here 'client.mjs') $origin $control $Out | Write-Host
      # The Host keeps its last rows only: what it wrote up to a failure is taken now, not after the steps that follow.
      if ($LASTEXITCODE) { $exit = $LASTEXITCODE; try { (Invoke-Host @{ action = 'logs' } 30) | ConvertTo-Json -Depth 8 | Set-Content (Join-Path $Out 'host-log-stream.json') -Encoding UTF8 } catch { "no Host log: $_" }; throw "client exit $exit" }; 'see client.json'
    } }
    # The mouse lock (a Host from 1.1.111 on): hold.ps1 is a program at the desktop that treats the pointer as games do.
    if (-not $special -and -not $From -and ($hostVersion -ge [version]'1.1.111' -or (Invoke-RestMethod "$control/state").host.capabilities.pointerHoldProtocol)) { $null = Step 'mouseLock' {
      # The first window of the test goes away meanwhile: both cover the screen above all others, and once the first one stayed over
      # hold.ps1's and got every click (GitHub 52314046404, windows-2022).
      Stop-Process -Id $screen.Id -Force; $null = $screen.WaitForExit(5000)
      $holder = Hold (Start-Process powershell.exe -ArgumentList '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$here\hold.ps1`"", '-Port', '8184' -PassThru -WindowStyle Hidden -RedirectStandardError (Join-Path $Out 'hold-errors.txt'))
      try { & node (Join-Path $here 'hold.mjs') $origin $control $Out 8184 | Write-Host; if ($LASTEXITCODE) { throw "hold exit $LASTEXITCODE" }; 'see hold.json' } finally {
        if (-not $holder.WaitForExit(3000)) { Stop-Process -Id $holder.Id -Force }
        $script:screen = Hold (Start-Process powershell.exe -ArgumentList '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$here\screen.ps1`"", '-Out', "`"$Out`"" -PassThru -WindowStyle Hidden -RedirectStandardError (Join-Path $Out 'screen-errors.txt'))
      }
    } }
    # The pen (a Host that takes one, pen-input-v1): pen.ps1 is a window at the desktop that writes down what Windows gives it of a pen.
    if (-not $special -and -not $From -and (Invoke-RestMethod "$control/state").host.capabilities.penInputProtocol) { $null = Step 'pen' {
      Stop-Process -Id $screen.Id -Force; $null = $screen.WaitForExit(5000)
      $penned = Hold (Start-Process powershell.exe -ArgumentList '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$here\pen.ps1`"", '-Port', '8185' -PassThru -WindowStyle Hidden -RedirectStandardError (Join-Path $Out 'pen-errors.txt'))
      try { & node (Join-Path $here 'pen.mjs') $origin $control $Out 8185 | Write-Host; if ($LASTEXITCODE) { $exit = $LASTEXITCODE; try { (Invoke-Host @{ action = 'logs' } 30) | ConvertTo-Json -Depth 8 | Set-Content (Join-Path $Out 'host-log-pen.json') -Encoding UTF8 } catch { "no Host log: $_" }; throw "pen exit $exit" }; 'see pen.json' } finally {
        if (-not $penned.WaitForExit(3000)) { Stop-Process -Id $penned.Id -Force }
        $script:screen = Hold (Start-Process powershell.exe -ArgumentList '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$here\screen.ps1`"", '-Out', "`"$Out`"" -PassThru -WindowStyle Hidden -RedirectStandardError (Join-Path $Out 'screen-errors.txt'))
      }
    } }
    # A phone's keyboard: keys.ps1 is a window at the desktop that takes keys as games do.
    if (-not $special -and -not $From) { $null = Step 'keys' {
      Stop-Process -Id $screen.Id -Force; $null = $screen.WaitForExit(5000)
      $keyed = Hold (Start-Process powershell.exe -ArgumentList '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$here\keys.ps1`"", '-Port', '8187' -PassThru -WindowStyle Hidden -RedirectStandardError (Join-Path $Out 'keys-errors.txt'))
      try { & node (Join-Path $here 'keys.mjs') $origin $control $Out 8187 | Write-Host; if ($LASTEXITCODE) { throw "keys exit $LASTEXITCODE" }; 'see keys.json' } finally {
        if (-not $keyed.WaitForExit(3000)) { Stop-Process -Id $keyed.Id -Force }
        $script:screen = Hold (Start-Process powershell.exe -ArgumentList '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$here\screen.ps1`"", '-Out', "`"$Out`"" -PassThru -WindowStyle Hidden -RedirectStandardError (Join-Path $Out 'screen-errors.txt'))
      }
    } }
    # A Host that was just installed and never started again said "mode_catalog_failed" until its next start (up to 1.1.118), and the phone waited for it
    # in vain. An earlier Host is started again here; from 1.1.119 on the word must not come.
    if ($Phone) { $null = Step 'freshHost' {
      $word = { "$((Invoke-RestMethod "$control/state").host.capabilities.viewportFailureReason)" }; Start-Sleep 5; $said = & $word
      if ($said -like 'mode_catalog*') { if ($hostVersion -ge [version]'1.1.119') { throw $said }; Restart-Service MultitapHost -Force; Start-Sleep 2; $null = Wait-For 'the Host after its restart' 90 { $h = (Invoke-RestMethod "$control/state").host; $h.connected -and $h.capabilities.streaming -and -not $h.capabilities.viewportFailureReason } }
      [ordered]@{ said = $said; now = & $word }
    }; $null = Step 'android' { (& (Join-Path $here '..\whole-chain-qa\emulator.ps1') -Gpu $PhoneGpu -Api $PhoneApi -Out (Join-Path $Out 'android')) -join '; ' }; $null = Step 'phone' {
      Stop-Process -Id $screen.Id -Force; $null = $screen.WaitForExit(5000); Get-Process MultitapHostSettings -ErrorAction SilentlyContinue | Stop-Process -Force
      try { & node (Join-Path $here '..\whole-chain-qa\chain.mjs') $origin $control (Join-Path $Out 'phone') $Phone $PhoneGames $KeyEater | Write-Host; if ($LASTEXITCODE) { throw "chain exit $LASTEXITCODE" }; 'see phone\chain.json' } finally {
        $script:screen = Hold (Start-Process powershell.exe -ArgumentList '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$here\screen.ps1`"", '-Out', "`"$Out`"" -PassThru -WindowStyle Hidden -RedirectStandardError (Join-Path $Out 'screen-errors.txt'))
      }
    } }
    # What follows is the plain run's.
    if ($Phone) { exit [int][bool]$failed }
    # Browsers under the pen's side button (-Browsers, files with commas): each has to select, also the one that takes the button for gestures.
    if ($Browsers) { foreach ($browser in $Browsers -split ',') { $null = Step "browser-$([IO.Path]::GetFileNameWithoutExtension($browser))" {
      Stop-Process -Id $screen.Id -Force; $null = $screen.WaitForExit(5000)
      try { & node (Join-Path $here 'browser.mjs') $origin $control $Out $browser | Write-Host; if ($LASTEXITCODE) { throw "browser exit $LASTEXITCODE" }; 'see its own file' } finally {
        $script:screen = Hold (Start-Process powershell.exe -ArgumentList '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$here\screen.ps1`"", '-Out', "`"$Out`"" -PassThru -WindowStyle Hidden -RedirectStandardError (Join-Path $Out 'screen-errors.txt'))
      }
    } } }
    # The update while somebody watches: the stream may stop for a moment and must come back by itself.
    if ($From) {
      # From 1.1.110 on an update asked for at the server leaves the desktop's icon as its user left it: deleted here, or under another
      # name (-Via app), and then that one opens the new version. A setup file run by hand makes the icon again.
      $icon = Join-Path ([Environment]::GetFolderPath('CommonDesktopDirectory')) 'Multitap Host.lnk'; $renamed = Join-Path (Split-Path $icon) 'This desktop.lnk'
      $since110 = [version][regex]::Match((Split-Path $Installer -Leaf), '\d+\.\d+\.\d+').Value -ge [version]'1.1.110'
      if ($since110) { $null = Step 'iconBefore' { if ($offered -and $Via -eq 'app') { Rename-Item -LiteralPath $icon (Split-Path -Leaf $renamed); 'renamed' } else { Remove-Item -LiteralPath $icon; 'deleted' } } }
      # Automatic sign-in stays on as well, with the record the earlier Host wrote.
      if ($since110) { . (Join-Path $here 'sign-in.ps1'); $null = Step 'signInBefore' { Start-EarlierSignIn } }
      $watch = Start-Process node -ArgumentList "`"$here\watch.mjs`"", $origin, $control, "`"$Out`"" -PassThru -WindowStyle Hidden -RedirectStandardOutput (Join-Path $Out 'watch.log') -RedirectStandardError (Join-Path $Out 'watch-errors.log')
      $null = Step 'update' {
        $null = Wait-For 'the stream to watch' 60 { Test-Path (Join-Path $Out 'watch-ready') }
        if ($offered -and $Via -eq 'auto') {
          # "Host 자동 업데이트" is turned on while somebody watches: the server may ask for nothing. Then the watcher leaves, and
          # the server asks by itself once nobody has been connected for its idle time (the product's own, 10 minutes).
          $on = Invoke-RestMethod -Method Post "$control/update?version=$($offered[0].version)&via=auto"; if ($on.status -ne 200 -or -not $on.body.enabled) { throw ($on | ConvertTo-Json -Compress -Depth 6) }
          Start-Sleep -Seconds 50; $held = Invoke-RestMethod "$control/update"
          if ($held.steps -or $held.auto.state -ne 'waiting' -or $held.auto.inUse -ne 1 -or $held.auto.version -ne $offered[0].version) { throw "while watched: $($held | ConvertTo-Json -Compress -Depth 6)" }
          Set-Content (Join-Path $Out 'watch-end') 'end'; if (-not $watch.WaitForExit(90000)) { $watch.Kill() }
          $done = Wait-For 'the end of the update the server asks for by itself' ([int]($held.auto.idleMs / 1000) + 300) { $v = Invoke-RestMethod "$control/update"; if ($v.steps -and $v.steps[-1].status -in 'completed', 'failed', 'rejected', 'unknown', 'expired') { $v } }
          $installing = @($done.steps | Where-Object status -eq 'installing'); $gone = @($installing | Where-Object { -not $_.host })[0]; $first = $done.steps[0]; $last = $done.steps[-1]
          if ($last.status -ne 'completed' -or $last.code) { throw ($done.steps | ConvertTo-Json -Compress) }
          $idle = $first.ms - $done.watchedMs
          if ($first.source -ne 'auto' -or $idle -lt $held.auto.idleMs -or @($done.steps | Where-Object sessions).Count) { throw "asked $idle ms after the last connection (idle time $($held.auto.idleMs)): $($done | ConvertTo-Json -Compress -Depth 6)" }
          # The first desktop is watched on the new version for the product's two minutes before the version counts as good.
          $watched = (Invoke-RestMethod "$control/update").auto
          $settled = Wait-For 'the switch to say every desktop is current' ([int]($held.auto.settleMs / 1000) + 120) { $v = Invoke-RestMethod "$control/update"; if ($v.auto.state -eq 'current') { $v.auto } }
          $events = @((Invoke-RestMethod "$control/state").events); $turned = @($events | Where-Object event -eq 'host_auto_update_on').Count; $requested = @($events | Where-Object { $_.event -eq 'host_update_requested' -and $_.subject -like '*:auto' }).Count
          if ($turned -ne 1 -or $requested -ne 1 -or @($events | Where-Object event -eq 'host_auto_update_stopped').Count) { throw "records: on $turned, requested $requested" }
          return [ordered]@{ asked = $false; via = $Via; whileWatched = $held.auto.state; askedAfterIdleMs = $idle; idleMs = $held.auto.idleMs; downloadedMs = $installing[0].ms - $first.ms; goneMs = $gone.ms - $first.ms; backMs = $last.ms - $first.ms; afterUpdate = $watched.state; after = $settled.state; version = (Get-Item (Join-Path $bin 'MultitapHost.exe')).VersionInfo.ProductVersion; driver = (Invoke-Host @{ action = 'prerequisiteStatus' }).prerequisites.display.state; steps = $done.steps }
        }
        if ($offered) {
          $asked = Invoke-RestMethod -Method Post "$control/update?version=$($offered[0].version)&via=$Via"; if ($asked.status -ne 202 -or -not $asked.body.results[0].started) { throw ($asked | ConvertTo-Json -Compress -Depth 6) }
          $done = Wait-For 'the end of the update' 300 { $v = Invoke-RestMethod "$control/update"; if ($v.steps -and $v.steps[-1].status -in 'completed', 'failed', 'rejected', 'unknown', 'expired') { $v } }
          $installing = @($done.steps | Where-Object status -eq 'installing'); $gone = @($installing | Where-Object { -not $_.host })[0]; $last = $done.steps[-1]
          if ($last.status -ne 'completed' -or $last.code) { throw ($done.steps | ConvertTo-Json -Compress) }
          return [ordered]@{ asked = $true; via = $Via; downloadedMs = $installing[0].ms; goneMs = $gone.ms; backMs = $last.ms; watchedAtInstall = $installing[0].sessions; version = (Get-Item (Join-Path $bin 'MultitapHost.exe')).VersionInfo.ProductVersion; driver = (Invoke-Host @{ action = 'prerequisiteStatus' }).prerequisites.display.state; steps = $done.steps }
        }
        # From 1.1.109 on the installer waits for another installation. One seems to be at work for the first 20 seconds here
        # (Windows Installer's own lock is held): the Host has to go on streaming meanwhile.
        $lock = $null; $serving = (Get-CimInstance Win32_Service -Filter "Name='MultitapHost'").ProcessId
        if ([version][regex]::Match((Split-Path $Installer -Leaf), '\d+\.\d+\.\d+').Value -ge [version]'1.1.109') { $lock = [Threading.Mutex]::new($false, 'Global\_MSIExecute'); $null = $lock.WaitOne() }
        try {
          $at = Get-Date; $setup = Start-Process $Installer -PassThru
          if ($lock) {
            if ($setup.WaitForExit(20000)) { throw "the installer did not wait for another installation: exit code $($setup.ExitCode)" }
            Save-Screen 'update-other-installation'; if ((Get-CimInstance Win32_Service -Filter "Name='MultitapHost'").ProcessId -ne $serving) { throw 'the Host service was stopped while another installation ran' }
          }
        } finally { if ($lock) { $lock.ReleaseMutex(); $lock.Dispose() } }
        if (-not $setup.WaitForExit(600000)) { Save-Screen 'update-waiting'; $setup.Kill(); throw 'the installer did not end within 10 minutes' }
        $took = [int]((Get-Date) - $at).TotalSeconds; if ($setup.ExitCode -ne 0) { throw "exit code $($setup.ExitCode)" }
        $null = Wait-For 'the Host service' 30 { Get-Service MultitapHost | Where-Object Status -eq Running }
        [ordered]@{ exit = $setup.ExitCode; seconds = $took; version = (Get-Item (Join-Path $bin 'MultitapHost.exe')).VersionInfo.ProductVersion; driver = (Invoke-Host @{ action = 'prerequisiteStatus' }).prerequisites.display.state }
      }
      Set-Content (Join-Path $Out 'watch-end') 'end'; if (-not $watch.WaitForExit(90000)) { $watch.Kill() }
      # With -Via auto the watcher left before anything was asked: its one connection must have gone on to its own end.
      $null = Step 'updateStream' { $v = Get-Content (Join-Path $Out 'watch.json') -Raw | ConvertFrom-Json; if (-not $v.ok -or ($Via -eq 'auto' -and $offered -and ($v.connections -ne 1 -or $v.ended))) { throw ($v | ConvertTo-Json -Compress -Depth 5) }; $v }
      $null = Step 'afterUpdate' { $env:HOST_VERSION = (Get-Item (Join-Path $bin 'MultitapHost.exe')).VersionInfo.ProductVersion; & node (Join-Path $here 'client.mjs') $origin $control $Out | Write-Host; if ($LASTEXITCODE) { throw "client exit $LASTEXITCODE" }; 'see client.json' }
      if ($since110) { $null = Step 'updateIcon' {
        $want = if (-not $offered) { $icon } elseif ($Via -eq 'app') { $renamed } else { '' }
        $product = (Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\*' | Where-Object DisplayName -like 'Multitap*Host*').PSChildName
        $links = @(Get-ChildItem (Split-Path $icon) -Filter *.lnk | ForEach-Object FullName); $ours = @($links | Where-Object { [Probe.Links]::Product($_) -eq $product }) -join ', '
        if ($ours -ne $want -or ($want -ne $icon -and $links -contains $icon)) { throw "on the desktop: $($links -join ', '); of the installed Host: `"$ours`", not `"$want`"" }
        # Where there is no icon the Start menu has it.
        $opened = if ($want) { $want } else { Join-Path ([Environment]::GetFolderPath('CommonPrograms')) 'Multitap\Multitap Host.lnk' }
        Get-Process MultitapHostSettings -ErrorAction SilentlyContinue | Stop-Process -Force; Start-Process $opened
        $null = Wait-For "Host settings opened with $opened" 40 { Get-Process MultitapHostSettings | Where-Object MainWindowHandle -ne 0 }; Get-Process MultitapHostSettings | Stop-Process -Force
        [ordered]@{ asked = [bool]$offered; via = $Via; icon = $ours; opened = $opened }
      } }
      if ($since110) { $null = Step 'signInAfter' { Test-EarlierSignIn } }
    }
    if ($appInstaller) {
      # The test desktop's picture covers everything: a small one takes its place, the app needs the room.
      Stop-Process -Id $screen.Id -Force
      $screen = Hold (Start-Process powershell.exe -ArgumentList '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$here\screen.ps1`"", '-Out', "`"$Out`"", '-Small' -PassThru -WindowStyle Hidden -RedirectStandardError (Join-Path $Out 'screen-errors.txt'))
      if ($AppRounds -gt 0) { $sampler = Hold (Start-Process powershell.exe -ArgumentList '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$here\sampler.ps1`"", '-Out', "`"$Out`"", '-Broker', $broker.Id -PassThru -WindowStyle Hidden) }
      # Which programs take the processor while the devices are used (load.txt, every two seconds): a step that is slow here says so by itself, not why.
      if ($Devices) { $loads = Hold (Start-Process powershell.exe -ArgumentList '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$here\..\windows-app-qa\load.ps1`"", '-Out', "`"$Out`"" -PassThru -WindowStyle Hidden) }
      . (Join-Path $here '..\windows-app-qa\app.ps1'); . (Join-Path $here 'with-app.ps1')
    }
    if ($SoakMinutes -gt 0) {
      if (-not $sampler) { $sampler = Hold (Start-Process powershell.exe -ArgumentList '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$here\sampler.ps1`"", '-Out', "`"$Out`"", '-Broker', $broker.Id -PassThru -WindowStyle Hidden) }
      $waiting = Hold (Start-Process powershell.exe -ArgumentList '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$here\waiting.ps1`"", '-Out', "`"$Out`"" -PassThru -WindowStyle Hidden)
      $null = Step 'soak' {
        & node (Join-Path $here 'soak.mjs') $origin $control $Out $SoakMinutes $Seed $SoakOnly | Write-Host
        if ($LASTEXITCODE) { throw "soak exit $LASTEXITCODE" }; 'see soak.json'
      }
    }
    # The service stopped and started again and again: none of its processes may die instead of ending (stops.mjs).
    if ($Stops -gt 0) { $null = Step 'stops' {
      & node (Join-Path $here 'stops.mjs') $origin $control $Out $Stops $(if ($StopsHeap) { 'heap' } else { 'plain' }) $StopsMinutes $Seed | Write-Host
      if ($LASTEXITCODE) { throw "stops exit $LASTEXITCODE" }; 'see stops.json'
    } }
    # host-awake-v1 (a Host from 1.1.101 on): the keep-awake switch, after every stream of this run: the step restarts
    # the Host's service, and the streams above are to run on the process that lived through the installation. The
    # real Host asks Windows not to go to sleep by itself (powercfg lists the request under SYSTEM with the Host's
    # reason), keeps the choice over a restart of its service without anybody asking again, gives the request back
    # when the switch is turned off, and takes a choice made in Host settings without a restart. The removal below
    # then follows a restarted service in this run; the runs with an update remove the process that streamed.
    if ($connected -and -not $From -and -not $LockScreen -and -not $Speaker -and -not $RemoveLocked -and $hostVersion -ge [version]'1.1.101') { $null = Step 'awake' {
      $listed = { @(@(& powercfg.exe /requests) -match 'Multitap Host') }
      $file = Join-Path $env:ProgramData 'Multitap\Host\private\host-awake.json'
      # The Host appends to its record and renames a full one while this reads it: opened so that it may.
      $lines = { param($path) $stream = New-Object IO.FileStream $path, 'Open', 'Read', 'ReadWrite,Delete'; try { (New-Object IO.StreamReader $stream).ReadToEnd() -split "`n" } finally { $stream.Dispose() } }
      $rows = { @(Get-ChildItem (Join-Path $env:ProgramData 'Multitap') -Recurse -Filter 'events*.jsonl' -ErrorAction SilentlyContinue | ForEach-Object { & $lines $_.FullName } | Where-Object { $_ -match '"action":289\b' }) }
      # The question as the server asks it. One that got no answer within the server's 5 s is asked again and counted.
      $asks = @{ on = 0; off = 0 }
      $ask = { param($want) $word = if ($want) { 'on' } else { 'off' }; Wait-For "the Host's answer to $word" 40 { $v = Invoke-RestMethod -Method Post "$control/awake?on=$([int]$want)"; if ($v.step -eq 'awake') { $asks[$word]++; if ($v.answer) { $v } } } }
      $told = { param($want, $what) Wait-For $what 40 { $v = Invoke-RestMethod "$control/awake"; if ($v.connected -and $v.told -eq $want) { $v } } }
      $before = & $listed; if ($before) { throw "a request before anybody asked: $($before -join ' | ')" }
      $on = & $ask $true
      if ($on.answer.enabled -ne $true -or $on.answer.code -ne '' -or $on.told -ne $true) { throw "not turned on: $($on | ConvertTo-Json -Compress -Depth 6)" }
      $held = & $listed; if (-not $held) { throw "Windows lists no request: $((& powercfg.exe /requests) -join ' | ')" }
      $saved = [IO.File]::ReadAllText($file); if ($saved -ne '{"awake":true}') { throw "the file says: $saved" }
      # A restart of the service: the new process holds the request again by itself, from the file.
      Restart-Service MultitapHost -Force
      $again = Wait-For 'the request after the restart' 60 { $v = & $listed; if ($v) { $v } }
      $back = Wait-For 'the Host back at the server' 90 { $v = Invoke-RestMethod "$control/awake"; $s = Invoke-RestMethod "$control/state"; if ($v.connected -and $v.told -eq $true -and $s.host.capabilities.streaming) { $v } }
      $started = Wait-For 'the row of the start' 20 { $v = @(& $rows | Where-Object { $_ -match '"stage":2\b' }); if ($v) { $v } }
      $off = & $ask $false
      if ($off.answer.enabled -ne $false -or $off.answer.code -ne '' -or $off.told -ne $false) { throw "not turned off: $($off | ConvertTo-Json -Compress -Depth 6)" }
      $after = & $listed; if ($after) { throw "the request stayed: $($after -join ' | ')" }
      $saved = [IO.File]::ReadAllText($file); if ($saved -ne '{"awake":false}') { throw "the file says: $saved" }
      # Host settings (its own helper, as the window calls it): shown, turned on and off at the PC itself, taken by
      # the running service, and told to the server without anybody asking from there.
      $shown = (Invoke-Host @{ action = 'status' } 120).status.keepAwake.enabled; if ($shown -ne $false) { throw "Host settings shows: $shown" }
      $set = Invoke-Host @{ action = 'setKeepAwake'; enabled = $true } 60
      if ($set.keepAwake.enabled -ne $true -or $set.keepAwake.serviceTold -ne $true) { throw "Host settings did not turn it on: $($set | ConvertTo-Json -Compress -Depth 6)" }
      $local = Wait-For 'the request asked for in Host settings' 30 { $v = & $listed; if ($v) { $v } }
      $null = & $told $true 'the server told of the choice made at the PC'
      $shown = (Invoke-Host @{ action = 'status' } 120).status.keepAwake.enabled; if ($shown -ne $true) { throw "Host settings shows: $shown" }
      $null = Wait-For 'the row of the change at the PC' 20 { $v = @(& $rows | Where-Object { $_ -match '"stage":3\b' }); if ($v) { $v } }
      $unset = Invoke-Host @{ action = 'setKeepAwake'; enabled = $false } 60
      if ($unset.keepAwake.enabled -ne $false -or $unset.keepAwake.serviceTold -ne $true) { throw "Host settings did not turn it off: $($unset | ConvertTo-Json -Compress -Depth 6)" }
      $null = Wait-For 'the request given back' 30 { -not (& $listed) }
      $null = & $told $false 'the server told that it is off'
      $null = Wait-For 'the row of the change back at the PC' 20 { $v = @(& $rows | Where-Object { $_ -match '"stage":4\b' }); if ($v) { $v } }
      $saved = [IO.File]::ReadAllText($file); if ($saved -ne '{"awake":false}') { throw "the file says: $saved" }
      [ordered]@{ held = @($held).Count; afterRestart = @($again).Count; fromSettings = @($local).Count; told = $back.told; asksOn = $asks.on; asksOff = $asks.off; rows = $(try { @(& $rows).Count } catch { -1 }); request = "$($held | Select-Object -First 1)" }
    } }
    # Somebody changes the Windows password after automatic sign-in was turned on (a Host from 1.1.110 on).
    if ($connected -and -not $From -and -not $LockScreen -and -not $Speaker -and -not $RemoveLocked -and $hostVersion -ge [version]'1.1.110') { . (Join-Path $here 'sign-in.ps1'); $null = Step 'autoSignIn' { Test-SignIn } }
    # The desktop goes on as a local PC (or a VM) and back: Host settings say what it is now, not what it was when it was approved (desktop_name.hpp, a Host from 1.1.125 on).
    if ($connected -and -not $From -and -not $Phone -and -not $RemoveLocked -and $hostVersion -ge [version]'1.1.125') { $null = Step 'kind' {
      $seen = @("$((Invoke-Host @{ action = 'status' } 120).status.desktopId)")
      foreach ($n in 1, 2) { $v = Invoke-RestMethod -Method Post "$control/kind"; $seen += Wait-For "Host settings to say $($v.id)" 90 { $now = "$((Invoke-Host @{ action = 'status' } 120).status.desktopId)"; if ($now -eq $v.id) { $now } } }
      if ((@($seen | ForEach-Object { $_.Substring(0, 3) }) -join ' ') -notin 'pve pc- pve', 'pc- pve pc-') { throw ($seen -join ', ') }
      [ordered]@{ said = $seen; registered = (Invoke-Host @{ action = 'status' } 120).status.registered }
    } }
    # Read before the removal takes them away.
    try { (Invoke-Host @{ action = 'logs' } 30) | ConvertTo-Json -Depth 8 | Set-Content (Join-Path $Out 'host-log.json') -Encoding UTF8 } catch { "no Host log: $_" }
    if ($screen -and -not $screen.HasExited) { Stop-Process -Id $screen.Id -Force }
    Get-Process MultitapHostSettings -ErrorAction SilentlyContinue | Stop-Process -Force
    # A printer that waits for somebody who is signed out (print_redirection.hpp), and a port: nobody is left to take them away.
    $null = Step 'printer left' {
      if (-not (Get-PrinterDriver -Name 'Microsoft Print To PDF' -ErrorAction SilentlyContinue)) { return 'no PDF driver here' }
      $name = "Multitap $([char]0xD504)$([char]0xB9B0)$([char]0xD130) (PC)"
      foreach ($n in 50998, 50999) { Add-PrinterPort -Name "Multitap_Print_$n" -PrinterHostAddress '127.0.0.1' -PortNumber $n }; Add-Printer -Name $name -DriverName 'Microsoft Print To PDF' -PortName 'Multitap_Print_50999'
      # Off its port, as the Host leaves it. Some Windows Server has no "nul:" port: the Host's queue stays on its own port there.
      $nul = @(Get-PrinterPort | ForEach-Object Name); if ($nul -notcontains 'nul:') { try { Add-PrinterPort -Name 'nul:' -ErrorAction Stop; $nul = 'made' } catch { $nul = "none: $_" } } else { $nul = 'there' }
      Start-Process rundll32.exe -ArgumentList 'printui.dll,PrintUIEntry', '/q', '/Xs', '/n', "`"$name`"", 'PortName', '"nul:"' -Wait
      $on = (Get-Printer -Name $name).PortName; if ($on -ne 'nul:' -and $nul -notlike 'none*') { throw "still on $on, nul: $nul, ports: $(@(Get-PrinterPort | ForEach-Object Name) -join ' ')" }
      @("nul: $nul") + @(Get-Printer | Where-Object Name -like 'Multitap*' | ForEach-Object { "$($_.Name) on $($_.PortName)" }) + @(Get-PrinterPort | Where-Object Name -like 'Multitap*' | ForEach-Object Name)
    }
    # Everything the Host brought goes (host_removal.hpp).
    if ($RemoveAfter) { Start-Sleep $RemoveAfter }
    $null = Step 'remove' {
      $v = Remove-Host 'remove.log'
      # With Windows open, and after lock-screen.ps1 with Windows locked and a layout that waits ('lockLeft'): the same is asked of both.
      if ([bool]$LockScreen -ne [bool]$v.locked) { throw "$(if ($v.locked) { 'Windows was locked' } else { 'Windows was not locked' }): $($v | ConvertTo-Json -Compress -Depth 5)" }
      if ($v.exit -ne 0 -or $v.left.Count) { throw ($v | ConvertTo-Json -Compress -Depth 5) }
      [ordered]@{ exit = $v.exit; locked = $v.locked; seconds = $v.seconds; winfsp = [bool](Get-Service WinFsp.Launcher -ErrorAction SilentlyContinue); screens = @([Windows.Forms.Screen]::AllScreens).Count }
    }
    if ($Speaker -and $connected) { $null = Step 'speaker left' { Get-SpeakerLeft } }
    # A program of ours that died instead of ending, at any time of this run: Windows wrote it down even when nothing else showed it (a
    # Host that died behind its last word was found this way only by chance; 2026-12-26). The earlier version that -From or -Before installed is told, not judged.
    $null = Step 'no crash' {
      $earlier = @($From, $Before | Where-Object { $_ } | ForEach-Object { if ((Split-Path -Leaf $_) -match '-(\d+\.\d+\.\d+)-') { $Matches[1] } })
      $died = @(Get-WinEvent -FilterHashtable @{ LogName = 'Application'; ProviderName = 'Application Error'; Id = 1000; StartTime = $began } -ErrorAction SilentlyContinue | Where-Object { "$($_.Properties[0].Value)" -like 'Multitap*' } | ForEach-Object {
        [pscustomobject]@{ at = $_.TimeCreated.ToString('HH:mm:ss'); program = "$($_.Properties[0].Value)"; version = "$($_.Properties[1].Value)"; module = "$($_.Properties[3].Value)"; code = "$($_.Properties[6].Value)"; offset = "$($_.Properties[7].Value)" } })
      $mine = @($died | Where-Object { $v = $_.version; -not @($earlier | Where-Object { $v -like "$_.*" }) })
      if ($mine) { throw ($mine | ConvertTo-Json -Compress) }; [ordered]@{ earlierVersion = $died }
    }
  }
} finally {
  if (-not (Test-Path (Join-Path $Out 'host-log.json'))) { try { (Invoke-Host @{ action = 'logs' } 30) | ConvertTo-Json -Depth 8 | Set-Content (Join-Path $Out 'host-log.json') -Encoding UTF8 } catch { "no Host log: $_" } }
  try { Invoke-RestMethod "$control/state" | ConvertTo-Json -Depth 10 | Set-Content (Join-Path $Out 'state-end.json') -Encoding UTF8 } catch { }
  foreach ($p in $waiting, $sampler, $loads, $screen, $broker) { if ($p -and -not $p.HasExited) { Stop-Process -Id $p.Id -Force } }
  Get-ChildItem $env:TEMP -Directory -Filter 'MultitapHostSetup-*' -ErrorAction SilentlyContinue | ForEach-Object { Get-ChildItem $_.FullName -Filter *.log | Copy-Item -Destination $Out }
  Get-WinEvent -FilterHashtable @{ LogName = 'System', 'Application'; Level = 1, 2; StartTime = $began } -ErrorAction SilentlyContinue | Select-Object TimeCreated, ProviderName, Id, Message | ConvertTo-Json -Depth 3 | Set-Content (Join-Path $Out 'windows-errors.json') -Encoding UTF8
}
exit [int]([bool]($failed -or $stopped))
