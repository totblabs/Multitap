# What the jobs share (read by start.ps1): the look from SYSTEM (look.cs), Windows' own events of locking and power, the Host's installer, an unreleased Host.
$here = 'C:\work\repo\tools\win11-qa'
Add-Type -Name Lock -Namespace Probe -MemberDefinition '[DllImport("user32", SetLastError=true)] public static extern bool LockWorkStation(); [DllImport("kernel32")] static extern uint WTSGetActiveConsoleSessionId(); [DllImport("wtsapi32")] static extern bool WTSQuerySessionInformationW(IntPtr h, uint s, int c, out IntPtr b, out int n); [DllImport("wtsapi32")] static extern void WTSFreeMemory(IntPtr p);
  public static int Flags() { IntPtr b; int n; if (!WTSQuerySessionInformationW(IntPtr.Zero, WTSGetActiveConsoleSessionId(), 25, out b, out n)) return -2; int v = Marshal.ReadInt32(b, 16); WTSFreeMemory(b); return v; }'
if (-not (Test-Path C:\work\look.exe)) { Add-Type -TypeDefinition (Get-Content -Raw "$here\look.cs") -ReferencedAssemblies System.Drawing, System.Core -OutputAssembly C:\work\look.exe -OutputType ConsoleApplication }
function Start-System([string]$name, [string]$arguments) {
  Register-ScheduledTask -TaskName $name -Action (New-ScheduledTaskAction -Execute C:\work\look.exe -Argument $arguments) -Principal (New-ScheduledTaskPrincipal -UserId SYSTEM -RunLevel Highest) -Settings (New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Hours 8)) -Force | Out-Null
  Start-ScheduledTask $name }
# Does the steps of look.cs as SYSTEM and tells what was seen; with -Lock Windows is locked first. Waits for their end.
function Look([string]$tag, [string]$steps, [switch]$Lock, [int]$minutes = 60) {
  Say "== $tag $steps"; if ($Lock) { if (-not [Probe.Lock]::LockWorkStation()) { Say "LockWorkStation error $([Runtime.InteropServices.Marshal]::GetLastWin32Error())" } }
  $log = "C:\out\$tag-steps.log"; Start-System look "launch C:\out `"$steps`" $tag-"; $told = 0; $all = @(); $end = (Get-Date).AddMinutes($minutes)
  do { Start-Sleep 2; if (Test-Path $log) { $all = @(Get-Content $log); for (; $told -lt $all.Count; $told += 12) { Say (($all[$told..([Math]::Min($told + 11, $all.Count - 1))]) -join "`n") }; if ($told -gt $all.Count) { $told = $all.Count } } } until (@($all -match ' END$').Count -or (Get-Date) -gt $end)
  if (-not @($all -match ' END$').Count) { Say "no end of $tag; $(Get-Content "C:\out\$tag-launch.log" -Raw)" }
  foreach ($file in Get-ChildItem C:\out -Filter "$tag-*.png") { Send $file.FullName $file.Name } }
# What Windows says of the console's session (WTSINFOEX): 0 is locked.
function Get-Locked { [Probe.Lock]::Flags() -eq 0 }
# The machine's own keyboard, as a person in front of it: until nothing asks for a sign-in any more.
function Open-Lock { for ($i = 0; $i -lt 5 -and (Get-Locked); $i++) { Press 'spc'; Start-Sleep 4; if (Get-Locked) { Press 'ret'; Start-Sleep 5 } }; Say "the keyboard of the machine was used, Windows is $(if (Get-Locked) { 'still locked' } else { 'unlocked' })" }
# Windows' own words for what it did, since a time.
function Say-Events([datetime]$since) {
  $want = @{ LogName = 'System'; ProviderName = 'Microsoft-Windows-Kernel-Power', 'Microsoft-Windows-Power-Troubleshooter', 'Microsoft-Windows-Winlogon'; StartTime = $since }, @{ LogName = 'Security'; Id = 4800, 4801, 4802, 4803, 4624, 4634; StartTime = $since }, @{ LogName = 'Microsoft-Windows-TerminalServices-LocalSessionManager/Operational'; StartTime = $since }
  $rows = @($want | ForEach-Object { Get-WinEvent -FilterHashtable $_ -ErrorAction SilentlyContinue } | Where-Object { $_.TimeCreated -lt (Get-Date) -and ($_.Id -ne 4624 -and $_.Id -ne 4634 -or $_.Message -match 'Logon Type:\s+(2|7|11|13)\b') } | Sort-Object TimeCreated | ForEach-Object { "$($_.TimeCreated.ToUniversalTime().ToString('HH:mm:ss.fff')) $($_.ProviderName -replace '^Microsoft-Windows-', '') $($_.Id) $(($_.Message -split "`n" | Select-Object -First 4) -join ' ' -replace '\s+', ' ')" })
  $rows | Set-Content "C:\out\events-$($since.ToString('HHmmss')).txt"; Say "events: $($rows.Count)"; for ($i = 0; $i -lt [Math]::Min($rows.Count, 90); $i += 10) { Say ($rows[$i..([Math]::Min($i + 9, $rows.Count - 1))] -join "`n") } }
function Say-Power {
  Say "sleep: $((powercfg /a) -join ' ' -replace '\s+', ' ')"
  foreach ($one in @('SUB_VIDEO VIDEOIDLE', 'SUB_VIDEO VIDEOCONLOCK', 'SUB_SLEEP STANDBYIDLE', 'SUB_SLEEP UNATTENDSLEEP', 'SUB_NONE CONSOLELOCK')) { $q = @(powercfg /qh SCHEME_CURRENT $one.Split(' ')[0] $one.Split(' ')[1] | Select-String 'Current AC|GUID Alias') -join ' ' -replace '\s+', ' '; Say "power $one`: $q" }
  Say "requests: $((powercfg /requests) -join ' ' -replace '\s+', ' ')"
  $w = Get-ItemProperty 'HKCU:\Control Panel\Desktop'; Say "screen saver active [$($w.ScreenSaveActive)] program [$($w.'SCRNSAVE.EXE')] secure [$($w.ScreenSaverIsSecure)] timeout [$($w.ScreenSaveTimeOut)] DelayLockInterval [$($w.DelayLockInterval)]; InactivityTimeoutSecs [$((Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\System').InactivityTimeoutSecs)]" }
# Security writes down each lock and unlock (4800, 4801).
function Start-Audit { & auditpol.exe /set /subcategory:'{0CCE921C-69AE-11D9-BED3-505054503030}' /success:enable | Out-Null }

# The released Host, as a person installs it, without a server: the installer, and the one question about the driver. Run as the account at its desktop.
function Get-Node { if (-not (Test-Path C:\node)) { Invoke-WebRequest -UseBasicParsing "$base/node.zip" -OutFile C:\work\node.zip; Expand-Archive C:\work\node.zip C:\ -Force; Rename-Item (Get-Item C:\node-v*).FullName C:\node }; $env:PATH = "C:\node;$env:PATH" }
function Get-HostInstaller { $name = (Invoke-WebRequest -UseBasicParsing "$base/host.txt").Content.Trim(); Invoke-WebRequest -UseBasicParsing "$base/$name" -OutFile "C:\work\$name"; "C:\work\$name" }
# An unreleased MultitapHost.exe (host.zip of the run) over the installed one. Says both versions; $false where the run has none.
function Use-TrialHost {
  if (-not (Test-Path C:\work\trial.zip)) { try { Invoke-WebRequest -UseBasicParsing "$base/host.zip" -OutFile C:\work\trial.zip } catch { Say 'no unreleased Host in this run'; return $false } }
  $bin = "$env:ProgramFiles\Multitap\Host\bin"; Expand-Archive C:\work\trial.zip C:\work\trial -Force; $was = (Get-FileHash "$bin\MultitapHost.exe").Hash.Substring(0, 12)
  Get-Process MultitapHostSettings -ErrorAction SilentlyContinue | Stop-Process -Force; Stop-Service MultitapHost -Force; Get-Process MultitapHost -ErrorAction SilentlyContinue | Stop-Process -Force; Start-Sleep 2
  foreach ($file in Get-ChildItem C:\work\trial -Recurse -File) { Copy-Item -LiteralPath $file.FullName "$bin\$($file.Name)" -Force }; Start-Service MultitapHost; Start-Sleep 3
  $now = Get-Item "$bin\MultitapHost.exe"; Say "Host $($now.VersionInfo.ProductVersion): $was replaced by $((Get-FileHash $now).Hash.Substring(0, 12)), service $((Get-Service MultitapHost).Status)"; $true }
# Installs it, and answers the driver's question as Host settings does. -Only: the machine's own display adapter is taken away afterwards, as on a PC without a monitor.
function Install-TheHost([switch]$Only, [switch]$AsItIs) {
  $setup = Start-Process (Get-HostInstaller) -PassThru; if (-not $setup.WaitForExit(600000)) { throw 'the installer did not end within 10 minutes' }; $exe = "$env:ProgramFiles\Multitap\Host\bin\MultitapHost.exe"
  for ($i = 0; $i -lt 60 -and (Get-Service MultitapHost -ErrorAction SilentlyContinue).Status -ne 'Running'; $i++) { Start-Sleep 1 }; Say "installer exit $($setup.ExitCode), Host $((Get-Item $exe).VersionInfo.ProductVersion), service $((Get-Service MultitapHost).Status)"
  # A fresh Windows 11 24H2 has no store of trusted publishers, and a Host up to 1.1.121 does not make it: certificate_store_failed. -AsItIs leaves that to the Host.
  $store = 'HKLM:\SOFTWARE\Microsoft\SystemCertificates\TrustedPublisher'; if (Test-Path $store) { Say 'the store of trusted publishers is there' } elseif ($AsItIs) { Say 'there is no store of trusted publishers' } else { New-Item $store | Out-Null; Say 'made the missing store for this test' }
  Get-Process MultitapHostSettings -ErrorAction SilentlyContinue | Stop-Process -Force; $driver = Ask-Host @{ action = 'installNativeDisplay'; confirmed = $true; trustConfirmed = $true }; Say "driver: $driver"
  if ($driver -match 'certificate_store_failed') {
    foreach ($name in 'Root', 'TrustedPublisher') { Say "store $name`: $(Test-Path "HKLM:\SOFTWARE\Microsoft\SystemCertificates\$name")" }
    Start-Sleep 30; Say "driver, asked again: $(Ask-Host @{ action = 'installNativeDisplay'; confirmed = $true; trustConfirmed = $true })" }
  if ($Only) { $real = @(Get-PnpDevice -Class Display -PresentOnly | Where-Object { $_.InstanceId -notlike 'ROOT\DISPLAY\*' -and $_.Status -eq 'OK' }); foreach ($one in $real) { Disable-PnpDevice -InstanceId $one.InstanceId -Confirm:$false }; Start-Sleep 8; Say "taken away: $($real.FriendlyName -join ', ')" }
  Say "displays: $(@(Get-PnpDevice -Class Display, Monitor -PresentOnly | ForEach-Object { "$($_.Class) $($_.FriendlyName) $($_.Status)" }) -join '; ')" }
# What Host settings does for every button: one JSON request on the Host program's standard input.
function Ask-Host([hashtable]$request, [int]$seconds = 300) {
  [Console]::InputEncoding = New-Object Text.UTF8Encoding $false; $start = New-Object Diagnostics.ProcessStartInfo "$env:ProgramFiles\Multitap\Host\bin\MultitapHost.exe", '--settings-rpc-stdin'
  $start.UseShellExecute = $false; $start.RedirectStandardInput = $true; $start.RedirectStandardOutput = $true; $start.CreateNoWindow = $true; $start.StandardOutputEncoding = [Text.Encoding]::UTF8; $start.EnvironmentVariables['MULTITAP_LANG'] = 'en'
  $p = [Diagnostics.Process]::Start($start); $reply = $p.StandardOutput.ReadToEndAsync(); $bytes = [Text.Encoding]::UTF8.GetBytes(($request | ConvertTo-Json -Compress -Depth 5)); $p.StandardInput.BaseStream.Write($bytes, 0, $bytes.Length); $p.StandardInput.Close()
  if (-not $p.WaitForExit($seconds * 1000)) { $p.Kill(); throw "$($request.action): no answer within $seconds s" }; $reply.Result.Trim() }
