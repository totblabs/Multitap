# The Host on a Windows that never had it (a machine made for this, thrown away afterwards): the installer a person
# downloads, the finishing step of Host settings, the connection request and its approval, then a real stream.
#   $env:MULTITAP_THROWAWAY_MACHINE = 'yes'; run.ps1 -Installer <MultitapHost-x.y.z.exe> -Out <folder>
# Writes <Out>\result.json (one row for each step) and pictures of the screen. Never run it on a machine somebody uses:
# it installs a display driver and, with the Host's own consent step, the certificate that driver is signed with.
param([Parameter(Mandatory)][string]$Installer, [Parameter(Mandatory)][string]$Out)
$ErrorActionPreference = 'Stop'
if ($env:MULTITAP_THROWAWAY_MACHINE -ne 'yes') { throw 'Set MULTITAP_THROWAWAY_MACHINE=yes on a machine made for this.' }
$here = $PSScriptRoot; New-Item -ItemType Directory -Force $Out | Out-Null; $Out = (Resolve-Path $Out).Path; $Installer = (Resolve-Path $Installer).Path
$origin = 'http://127.0.0.1:8080'; $control = 'http://127.0.0.1:8181'
$bin = Join-Path $env:ProgramFiles 'Multitap\Host\bin'
$steps = New-Object System.Collections.Generic.List[object]; $began = Get-Date; $failed = $false
Add-Type -AssemblyName System.Windows.Forms, System.Drawing

function Save-Screen([string]$name) {
  try {
    $b = [Windows.Forms.Screen]::PrimaryScreen.Bounds; $image = New-Object Drawing.Bitmap $b.Width, $b.Height; $g = [Drawing.Graphics]::FromImage($image)
    $g.CopyFromScreen($b.Location, [Drawing.Point]::Empty, $b.Size); $image.Save((Join-Path $Out "$name.png")); $g.Dispose(); $image.Dispose()
  } catch { "screen $name not saved: $_" }
}
function Step([string]$name, [scriptblock]$run, [switch]$Optional) {
  $at = Get-Date; $row = [ordered]@{ name = $name; ok = $false; ms = 0; value = $null; error = $null }
  try { $row.value = & $run; $row.ok = $true } catch { $row.error = "$_"; if (-not $Optional) { $script:failed = $true } }
  $row.ms = [int]((Get-Date) - $at).TotalMilliseconds; $steps.Add($row)
  $text = if ($row.ok) { ($row.value | ConvertTo-Json -Compress -Depth 8) } else { $row.error }
  Write-Host ('{0,6:0.0} {1} {2} {3}' -f ((Get-Date) - $began).TotalSeconds, $(if ($row.ok) { 'PASS' } else { 'FAIL' }), $name, $(if ("$text".Length -gt 900) { "$text".Substring(0, 900) } else { $text }))
  [ordered]@{ windows = $windows; steps = $steps } | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath (Join-Path $Out 'result.json') -Encoding UTF8
  Save-Screen ('{0:00}-{1}' -f $steps.Count, $name)
  $row.ok
}
function Wait-For([string]$what, [int]$seconds, [scriptblock]$test) {
  $end = (Get-Date).AddSeconds($seconds)
  while ($true) { $value = try { & $test } catch { $null }; if ($value) { return $value }; if ((Get-Date) -gt $end) { throw "$what`: not within $seconds s" }; Start-Sleep -Milliseconds 300 }
}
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

$os = Get-CimInstance Win32_OperatingSystem
$session = (Get-Process -Id $PID).SessionId
$windows = [ordered]@{ name = $os.Caption; build = $os.Version; session = $session; interactive = [Environment]::UserInteractive
  sessions = @((& query.exe session 2>$null) -replace '\s+', ' '); display = @(Get-CimInstance Win32_VideoController | ForEach-Object { "$($_.Name) $($_.CurrentHorizontalResolution)x$($_.CurrentVerticalResolution)" })
  screens = @([Windows.Forms.Screen]::AllScreens | ForEach-Object { "$($_.DeviceName) $($_.Bounds.Width)x$($_.Bounds.Height)" }); model = (Get-CimInstance Win32_ComputerSystem).Model
  uac = (Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\System').EnableLUA }
$windows | ConvertTo-Json -Depth 4 | Write-Host
$uuid = (Get-CimInstance Win32_ComputerSystemProduct).UUID.ToLowerInvariant()

$broker = Start-Process node -ArgumentList "`"$here\server.mjs`"", $origin, $uuid -RedirectStandardOutput (Join-Path $Out 'server.log') -RedirectStandardError (Join-Path $Out 'server-errors.log') -PassThru -WindowStyle Hidden
$screen = $null
try {
  $null = Step 'server' { (Wait-For 'the server' 30 { Invoke-RestMethod "$origin/healthz" }).version }
  # As a person does it: the downloaded file, started without any switch. No question is answered for it.
  $installed = Step 'install' {
    $setup = Start-Process $Installer -PassThru
    if (-not $setup.WaitForExit(600000)) { Save-Screen 'install-waiting'; $setup.Kill(); throw 'the installer did not end within 10 minutes' }
    if ($setup.ExitCode -ne 0) { throw "exit code $($setup.ExitCode)" }
    $service = Wait-For 'the Host service' 30 { Get-Service MultitapHost | Where-Object Status -eq Running }
    [ordered]@{ exit = $setup.ExitCode; service = "$($service.Status)"; version = (Get-Item (Join-Path $bin 'MultitapHost.exe')).VersionInfo.ProductVersion }
  }
  if ($installed) {
    $null = Step 'settingsWindow' { $w = Wait-For 'Host settings to open by itself' 40 { Get-Process MultitapHostSettings | Where-Object MainWindowHandle -ne 0 }; Start-Sleep 4; $w.MainWindowTitle }
    Get-Process MultitapHostSettings -ErrorAction SilentlyContinue | Stop-Process -Force
    $null = Step 'needs' { (Invoke-Host @{ action = 'prerequisiteStatus' }).prerequisites }
    $null = Step 'displayDriver' { (Invoke-Host @{ action = 'installNativeDisplay'; confirmed = $true; trustConfirmed = $true }).nativeDisplay }
    $null = Step 'winfsp' { (Invoke-Host @{ action = 'installWinfsp'; confirmed = $true }).winfsp }
    $null = Step 'check' {
      $file = Join-Path $Out 'host-check.json'; & powershell.exe -NoProfile -ExecutionPolicy Bypass -File (Join-Path $here '..\release\host-fresh-install-check.ps1') -Out $file | Out-Null; $code = $LASTEXITCODE
      $rows = (Get-Content -LiteralPath $file -Raw -Encoding UTF8 | ConvertFrom-Json).checks; $bad = @($rows | Where-Object { $_.required -and $_.state -ne 'ok' } | ForEach-Object { "$($_.id)=$($_.state)" })
      if ($code) { throw "exit $code`: $($bad -join ', ')" }; "$(@($rows).Count) items"
    }
    $null = Step 'request' { (Invoke-Host @{ action = 'requestConnection'; origin = $origin; httpConsentOrigin = $origin }).connectionRequest }
    $null = Step 'approve' { $answer = Wait-For 'the request at the server' 30 { $v = Invoke-RestMethod -Method Post "$control/approve"; if ($v.step -eq 'approve' -and $v.status -eq 200) { $v } }; $answer }
    $connected = Step 'host' { $state = Wait-For 'the Host at the server' 60 { $v = Invoke-RestMethod "$control/state"; if ($v.host.connected -and $v.host.capabilities.streaming) { $v } }; $state.host }
    if (-not $connected) { (Invoke-RestMethod "$control/state" | ConvertTo-Json -Depth 8) | Set-Content (Join-Path $Out 'state.json') }
    $screen = Start-Process powershell.exe -ArgumentList '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$here\screen.ps1`"", '-Out', "`"$Out`"" -PassThru -WindowStyle Hidden -RedirectStandardError (Join-Path $Out 'screen-errors.txt')
    $null = Step 'stream' {
      & node (Join-Path $here 'client.mjs') $origin $control $Out | Write-Host
      if ($LASTEXITCODE) { throw "client exit $LASTEXITCODE" }; 'see client.json'
    }
  }
} finally {
  try { (Invoke-Host @{ action = 'logs' } 30) | ConvertTo-Json -Depth 8 | Set-Content (Join-Path $Out 'host-log.json') -Encoding UTF8 } catch { "no Host log: $_" }
  try { Invoke-RestMethod "$control/state" | ConvertTo-Json -Depth 10 | Set-Content (Join-Path $Out 'state-end.json') -Encoding UTF8 } catch { }
  foreach ($p in $screen, $broker) { if ($p -and -not $p.HasExited) { Stop-Process -Id $p.Id -Force } }
  Get-ChildItem $env:TEMP -Directory -Filter 'MultitapHostSetup-*' -ErrorAction SilentlyContinue | ForEach-Object { Get-ChildItem $_.FullName -Filter *.log | Copy-Item -Destination $Out }
  Get-WinEvent -FilterHashtable @{ LogName = 'System', 'Application'; Level = 1, 2; StartTime = $began } -ErrorAction SilentlyContinue | Select-Object TimeCreated, ProviderName, Id, Message | ConvertTo-Json -Depth 3 | Set-Content (Join-Path $Out 'windows-errors.json') -Encoding UTF8
}
exit [int]$failed
