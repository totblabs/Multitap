# Builds and runs the Host test programs that build-native.ps1 does not run: every target of
# apps\windows_host\CMakeLists.txt whose name ends in Test and is not in that script's list.
# Until Host 1.1.58 no step ran them. The first runs (2026-12-07, 116 programs) found seven failing
# unseen: six on expectations gone stale or on the test's own file paths (one since the release
# before), all fixed, and one that does not compile.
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
  [ValidateSet('', 'nvenc', 'amf', 'qsv-mft')][string]$GpuBackend = ''
)
$ErrorActionPreference = 'Continue'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
$Source = [IO.Path]::GetFullPath((Join-Path $root $Source)); $Build = [IO.Path]::GetFullPath((Join-Path $root $Build))
. (Join-Path $root '.tools\msvc-portable\env.ps1')
$ninja = Join-Path $root '.tools\ninja\1.13.2\ninja.exe'
$tree = Join-Path $Build 'tree'
foreach ($p in $ninja, (Join-Path $tree 'build.ninja'), (Join-Path $Source 'CMakeLists.txt')) { if (-not (Test-Path -LiteralPath $p)) { throw "missing: $p" } }

# Not run here, with the reason. A test that needs something this script cannot give is not a failure.
$notRun = [ordered]@{
  'MultitapHostClipboardTest'                          = 'needs a new QA directory as its argument (clipboard end-to-end harness)'
  'MultitapHostClipboardPullCancelTest'                = 'needs a new QA directory as its argument (clipboard end-to-end harness)'
  'MultitapHostNativeStreamGroupExpiredTransactionTest' = 'needs a dedicated QA directory as its argument'
  'MultitapHostSigninDiagnosticHandoffTest'            = 'needs a fresh workspace path as its argument (sign-in backend, not built into the Host)'
  'MultitapHostSigninOriginalFileTest'                 = 'needs a fresh workspace path as its argument (sign-in backend, not built into the Host)'
  'MultitapHostCaptureArrivalLiveTest'                 = 'reads a live, changing desktop'
  'MultitapHostCaptureDirtyLiveTest'                   = 'reads a live, changing desktop'
  'MultitapHostMftTextureTest'                         = 'needs a GPU with a hardware H.264 Media Foundation encoder'
}
# Tests that take arguments this script can give.
$arguments = @{}
if ($GpuBackend) { $arguments['MultitapHostGpuH264InteropTest'] = @('--backend', $GpuBackend) }
else { $notRun['MultitapHostGpuH264InteropTest'] = 'needs -GpuBackend (the hardware encoder of this PC: nvenc, amf or qsv-mft)' }
# Run and reported every time, but not counted in the exit code: failures already recorded, with what is known.
# A test here that passes is reported too, so that its line is removed.
$knownFailing = [ordered]@{
  'MultitapHostSigninDiagnosticCoordinatorTest' = 'does not compile (ambiguous Concurrency); the sign-in backend is not built into the Host'
}

$all = [regex]::Matches((Get-Content -LiteralPath (Join-Path $Source 'CMakeLists.txt') -Raw), 'add_executable\((MultitapHost[A-Za-z0-9]*Test)\b') | ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique
$listed = [regex]::Matches((Get-Content -LiteralPath (Join-Path $PSScriptRoot 'build-native.ps1') -Raw), "'(MultitapHost[A-Za-z0-9]*Test)'") | ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique
$names = @($all | Where-Object { $listed -notcontains $_ -and -not $notRun.Contains($_) })
if (-not $names.Count) { throw 'no test target found' }
$hostExe = Join-Path $tree 'MultitapHost.exe'
$before = if (Test-Path -LiteralPath $hostExe) { (Get-FileHash -LiteralPath $hostExe).Hash.ToLowerInvariant() } else { '' }

# One build for all of them; a target that does not compile does not stop the others.
$buildLog = & $ninja -C $tree -j $Parallel -k 0 @names 2>&1 | Out-String
$buildCode = $LASTEXITCODE
$buildFailures = @($buildLog -split "`n" | Where-Object { $_ -match '^FAILED: ' })
"build: $($names.Count) targets, ninja exit $buildCode, $($buildFailures.Count) failed steps"

$scratch = Join-Path $Build 'other-tests-out'; New-Item -ItemType Directory -Force $scratch | Out-Null
$ok = 0; $failed = @(); $known = @(); $fixed = @()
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
    $p = Start-Process @start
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
    if ($knownFailing.Contains($t)) { $fixed += $t; "ok   $t (listed as failing: remove its line) :: $line" } else { "ok   $t :: $line" }
  } elseif ($knownFailing.Contains($t)) { $known += $t; "KNOWN $status $t :: $($knownFailing[$t]) :: $line" }
  else { $failed += $t; "$status $t :: $line" }
}
foreach ($t in $notRun.Keys) { if ($all -contains $t) { "not run $t :: $($notRun[$t])" } }
$after = if (Test-Path -LiteralPath $hostExe) { (Get-FileHash -LiteralPath $hostExe).Hash.ToLowerInvariant() } else { '' }
if ($before) { "MultitapHost.exe before $before after $after same=" + ($before -eq $after) } else { 'MultitapHost.exe: none in this tree (not a release build)' }
"other tests: $ok ok, $($failed.Count) failed, $($known.Count) failing as listed, $(@($notRun.Keys | Where-Object { $all -contains $_ }).Count) not run, of $($all.Count - $listed.Count) outside build-native"
if ($failed.Count) { 'failed: ' + ($failed -join ' ') }
if ($before -ne $after) { 'MultitapHost.exe changed: this tree is no longer the release build'; exit 99 }
exit $failed.Count
