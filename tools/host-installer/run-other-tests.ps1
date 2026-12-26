# Builds and runs the Host test programs that build-native.ps1 does not run: every target of
# apps\windows_host\CMakeLists.txt whose name ends in Test and is not in that script's list.
# Until Host 1.1.58 no step ran them. The first runs (2026-12-07, 116 programs) found seven failing
# unseen: six on expectations gone stale or on the test's own file paths (one since the release
# before) and one compiler name clash. All seven have since been fixed.
# Until 2026-12-18 only the MultitapHost* names were picked, so the nine Windows-app and setup tests
# built here (MultitapClient*, MultitapStreamMetricsTest, ...) never ran; one had failed since before
# 2026-11-08 on a stale expectation. Every Multitap*Test name is picked now.
#   powershell -ExecutionPolicy Bypass -File tools\host-installer\run-other-tests.ps1 -Build .artifacts\h<NN>-native
# Run it from Bash as `powershell.exe -NoProfile -ExecutionPolicy Bypass -File ... > log 2>&1`.
# Only test targets are built, so MultitapHost.exe keeps its hash (compared at the end).
# -GpuBackend nvenc|amf|qsv-mft also runs the hardware encoder test on this PC's GPU (it refuses to pick one itself).
# Exit code: the number of tests that failed without being listed below (0 when none).
param(
  [Parameter(Mandatory)][string]$Build,
  [string]$Source = 'apps\windows_host',
  [int]$Parallel = [Math]::Min(8, [Environment]::ProcessorCount),
  [int]$TimeoutSeconds = 180,
  [ValidateSet('', 'nvenc', 'amf', 'qsv-mft')][string]$GpuBackend = '',
  [string]$ToolRoot = ''
)
$ErrorActionPreference = 'Continue'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
if ($ToolRoot) { $ToolRoot = (Resolve-Path -LiteralPath $ToolRoot).Path }
else { $ToolRoot = Join-Path $root '.tools' }
$Source = [IO.Path]::GetFullPath((Join-Path $root $Source)); $Build = [IO.Path]::GetFullPath((Join-Path $root $Build))
. (Join-Path $ToolRoot 'msvc-portable\env.ps1')
$ninja = Join-Path $ToolRoot 'ninja\1.13.2\ninja.exe'
$tree = Join-Path $Build 'tree'
foreach ($p in $ninja, (Join-Path $tree 'build.ninja'), (Join-Path $Source 'CMakeLists.txt')) { if (-not (Test-Path -LiteralPath $p)) { throw "missing: $p" } }

# Not run here, with the reason. A test that needs something this script cannot give is not a failure.
$notRun = [ordered]@{
  'MultitapHostClipboardTest'                          = 'run separately with an isolated window station and a new run-* directory'
  'MultitapHostCaptureArrivalLiveTest'                 = 'reads a live, changing desktop'
  'MultitapHostCaptureDirtyLiveTest'                   = 'reads a live, changing desktop'
  'MultitapHostMftTextureTest'                         = 'needs a GPU with a hardware H.264 Media Foundation encoder'
}
# Tests that take arguments this script can give.
$arguments = @{}
if ($GpuBackend) { $arguments['MultitapHostGpuH264InteropTest'] = @('--backend', $GpuBackend) }
else { $notRun['MultitapHostGpuH264InteropTest'] = 'needs -GpuBackend (the hardware encoder of this PC: nvenc, amf or qsv-mft)' }
$all = [regex]::Matches((Get-Content -LiteralPath (Join-Path $Source 'CMakeLists.txt') -Raw), 'add_executable\((Multitap[A-Za-z0-9]*Test)\b') | ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique
$listed = [regex]::Matches((Get-Content -LiteralPath (Join-Path $PSScriptRoot 'build-native.ps1') -Raw), "'(Multitap[A-Za-z0-9]*Test)'") | ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique
$names = @($all | Where-Object { $listed -notcontains $_ -and -not $notRun.Contains($_) })
if (-not $names.Count) { throw 'no test target found' }
$hostExe = Join-Path $tree 'MultitapHost.exe'
$before = if (Test-Path -LiteralPath $hostExe) { (Get-FileHash -LiteralPath $hostExe).Hash.ToLowerInvariant() } else { '' }

# One build for all of them; a target that does not compile does not stop the others.
# Below normal, as in build-native.ps1: it uses every core for minutes, and somebody may be looking at this machine over a stream.
$self = Get-Process -Id $PID; $priority = $self.PriorityClass; $self.PriorityClass = 'BelowNormal'
$buildLog = & $ninja -C $tree -j $Parallel -k 0 @names 2>&1 | Out-String
$buildCode = $LASTEXITCODE
$self.PriorityClass = $priority
$buildFailures = @($buildLog -split "`n" | Where-Object { $_ -match '^FAILED: ' })
"build: $($names.Count) targets, ninja exit $buildCode, $($buildFailures.Count) failed steps"

# Nested journal transactions append several temporary names. Keep the base
# short, and keep every run's logs and fixtures in its own directory.
$scratch = Join-Path $root ('.artifacts\ht-' + [guid]::NewGuid().ToString('N').Substring(0, 12))
New-Item -ItemType Directory -Path $scratch -ErrorAction Stop | Out-Null
"test output: $scratch"
# The clipboard cancellation and original file tests create their own leaf.
# The other two need an existing, empty directory. Use relative paths so the
# narrow-character test entry points work with non-ASCII checkout names.
$workspaces = @{
  MultitapHostClipboardPullCancelTest = 'run-pull-cancel'
  MultitapHostNativeStreamGroupExpiredTransactionTest = 'tx'
  MultitapHostSigninDiagnosticHandoffTest = 'handoff'
  MultitapHostSigninOriginalFileTest = '.artifacts\signin-original-file-test'
}
foreach ($name in $workspaces.Keys) {
  if ($names -notcontains $name) { continue }
  $path = $workspaces[$name]
  $arguments[$name] = @($path)
  if ($name -eq 'MultitapHostClipboardPullCancelTest') { continue }
  if ($name -eq 'MultitapHostSigninOriginalFileTest') { $path = Split-Path -Parent $path }
  New-Item -ItemType Directory -Path (Join-Path $scratch $path) -ErrorAction Stop | Out-Null
}
$ok = 0; $failed = @()
foreach ($t in $names) {
  $exe = Join-Path $tree "$t.exe"; $status = ''; $line = ''
  # A program left from an earlier build is not this build's: a target ninja reports as FAILED is not run.
  $brokenNow = @($buildFailures | Where-Object { $_ -match [regex]::Escape("$t.dir") -or $_ -match [regex]::Escape("$t.exe") }).Count -gt 0
  if ($brokenNow -or -not (Test-Path -LiteralPath $exe)) {
    $status = 'NOBUILD'; $line = (($buildLog -split "`n" | Where-Object { $_ -match [regex]::Escape($t) -and $_ -match 'error' } | Select-Object -First 1) -replace '\s+', ' ')
  } else {
    $stdout = Join-Path $scratch "$t.out"; $stderr = Join-Path $scratch "$t.err"
    $start = @{ FilePath = $exe; WorkingDirectory = $scratch; NoNewWindow = $true; PassThru = $true; RedirectStandardOutput = $stdout; RedirectStandardError = $stderr }
    if ($arguments.ContainsKey($t)) { $start.ArgumentList = $arguments[$t] }
    $p = Start-Process @start -ErrorAction Stop
    $null = $p.Handle  # without the handle Windows PowerShell 5.1 reports no exit code
    if (-not $p.WaitForExit($TimeoutSeconds * 1000)) { try { $p.Kill() } catch { }; $status = 'TIMEOUT' }
    else {
      $code = $p.ExitCode
      $tail = @(Get-Content -LiteralPath $stdout -ErrorAction SilentlyContinue | Select-Object -Last 1) + @(Get-Content -LiteralPath $stderr -ErrorAction SilentlyContinue | Select-Object -Last 2)
      $line = (($tail -join ' | ') -replace '\s+', ' ')
      $status = if ($null -eq $code) { 'NOCODE' } elseif ($code -eq 0) { 'ok' } else { "FAIL exit $code" }
    }
  }
  if ($line.Length -gt 240) { $line = $line.Substring(0, 240) }
  if ($status -eq 'ok') {
    $ok++
    "ok   $t :: $line"
  } else { $failed += $t; "$status $t :: $line" }
}
foreach ($t in $notRun.Keys) { if ($all -contains $t) { "not run $t :: $($notRun[$t])" } }
$after = if (Test-Path -LiteralPath $hostExe) { (Get-FileHash -LiteralPath $hostExe).Hash.ToLowerInvariant() } else { '' }
if ($before) { "MultitapHost.exe before $before after $after same=" + ($before -eq $after) } else { 'MultitapHost.exe: none in this tree (not a release build)' }
$skipped = @($notRun.Keys | Where-Object { $all -contains $_ -and $listed -notcontains $_ }).Count
"other tests: $ok ok, $($failed.Count) failed, $skipped not run, of $($names.Count + $skipped) outside build-native"
if ($failed.Count) { 'failed: ' + ($failed -join ' ') }
if ($before -ne $after) { 'MultitapHost.exe changed: this tree is no longer the release build'; exit 99 }
exit $failed.Count
