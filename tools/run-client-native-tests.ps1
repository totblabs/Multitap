# Builds and runs every native test program of the Windows app (the add_executable targets in
# apps\windows_client\windows\runner\CMakeLists.txt named multitap_*_smoke or multitap_*_test).
# Until app 1.1.71 a release ran only a few of them. The first whole run (2026-12-19, 45 programs) found
# one that no longer linked and two that still expected behaviour changed before 2026-11-08; no product fault.
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\run-client-native-tests.ps1 -ArtifactRoot .artifacts\c<NNN>a
# -ArtifactRoot is the folder build-portable-windows.ps1 wrote: the same build tree is used, and Multitap.exe keeps its hash.
# -PathTools takes the compiler and ninja from the caller's own environment (Visual Studio's, on a GitHub machine:
# .github/workflows/app-tests.yml) instead of from .tools.
# The real clipboard, keyboard and mouse are not touched. Exit code: the number of tests that failed.
param(
  [Parameter(Mandatory)][string]$ArtifactRoot,
  [string]$Only = '',
  [int]$Parallel = [Math]::Min(6, [Environment]::ProcessorCount),
  [int]$TimeoutSeconds = 180,
  [switch]$PathTools
)
$ErrorActionPreference = 'Continue'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$tree = [IO.Path]::GetFullPath((Join-Path $root (Join-Path $ArtifactRoot 'build-client')))
$lists = Join-Path $root 'apps\windows_client\windows\runner\CMakeLists.txt'
$ninja = if ($PathTools) { (Get-Command ninja.exe -ErrorAction Stop).Source } else { Join-Path $root '.tools\ninja\1.13.2\ninja.exe' }
foreach ($p in $ninja, (Join-Path $tree 'build.ninja'), $lists) { if (-not (Test-Path -LiteralPath $p)) { throw "missing: $p" } }
if (-not $PathTools) { . (Join-Path $root '.tools\msvc-portable\env.ps1') }

# Not run here, with the reason. A test that needs something this script cannot give is not a failure.
$notRun = [ordered]@{
  'multitap_decoder_smoke' = 'a tool for one recorded H.264 file, given by hand'
}
$names = @([regex]::Matches((Get-Content -LiteralPath $lists -Raw), 'add_executable\((multitap_[a-z0-9_]+_(?:smoke|test))\b') |
  ForEach-Object { $_.Groups[1].Value } | Sort-Object -Unique |
  Where-Object { -not $notRun.Contains($_) -and (-not $Only -or $_ -match $Only) })
if (-not $names.Count) { throw 'no test target found' }
$product = Get-ChildItem -LiteralPath (Join-Path $tree 'runner') -Filter 'Multitap.exe' -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1
$before = if ($product) { (Get-FileHash -LiteralPath $product.FullName).Hash } else { '' }

# The Host settings app is built from the same source folder and leaves its own version file there; CMake then refuses this
# tree ("CMake variant differs from generated resource identity"). Flutter's own step writes this build's version again.
if (-not $PathTools) {
  $label = [regex]::Match((Select-String -LiteralPath (Join-Path $tree 'build.ninja') -Pattern '-DFLUTTER_VERSION=' | Select-Object -First 1).Line, '-DFLUTTER_VERSION=\\"([0-9.]+)\+([0-9]+)\\"')
  $shared = Join-Path $root 'apps\windows_client\windows\flutter\ephemeral\generated_config.cmake'
  if (-not $label.Success) { throw 'the build tree names no version' }
  $line = "set(FLUTTER_VERSION `"$($label.Groups[1].Value)+$($label.Groups[2].Value)`" PARENT_SCOPE)"
  if (-not [IO.File]::ReadAllText($shared).Contains($line)) {
    $path = $env:PATH; . (Join-Path $root '.tools\flutter\env.ps1'); Push-Location (Join-Path $root 'apps\windows_client')
    try { & (Join-Path $root '.tools\flutter\bin\flutter.bat') build windows --release --no-pub --config-only "--build-name=$($label.Groups[1].Value)" "--build-number=$($label.Groups[2].Value)" 2>&1 | Out-Null } finally { Pop-Location; $env:PATH = $path }
    if (-not [IO.File]::ReadAllText($shared).Contains($line)) { throw 'Flutter did not write the version of this build' }
    "version file: $($label.Groups[1].Value)+$($label.Groups[2].Value) again (another program's build had left its own)"
  }
}

# One build for all of them; a target that does not compile does not stop the others.
$buildLog = & $ninja -C $tree -j $Parallel -k 0 @names 2>&1 | Out-String
$buildCode = $LASTEXITCODE
$buildFailures = @($buildLog -split "`n" | Where-Object { $_ -match '^FAILED: ' })
"build: $($names.Count) targets, ninja exit $buildCode, $($buildFailures.Count) failed steps"
if ($buildFailures.Count) { $buildFailures | ForEach-Object { "  $($_.Trim())" } }
if ($buildCode) { $said = @($buildLog -split "`n" | Where-Object { $_.Trim() }); @($said -match '\berror\b' | Select-Object -Unique -First 20) + @($said | Select-Object -Last 5) | ForEach-Object { "  | $($_.Trim())" } }

$scratch = Join-Path $root ('.artifacts\ct-' + [guid]::NewGuid().ToString('N').Substring(0, 12))
$fixtures = Join-Path $scratch 'fixtures'
New-Item -ItemType Directory -Path $fixtures -ErrorAction Stop | Out-Null
"test output: $scratch"
$find = { param($name) Get-ChildItem -LiteralPath (Join-Path $tree 'qa') -Filter "$name.exe" -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1 }

# The decoded pictures two tests read are written by a third one on this PC.
$withFixtures = 'multitap_resize_hold_smoke', 'multitap_thumbnail_engine_smoke'
if (@($names | Where-Object { $withFixtures -contains $_ }).Count) {
  $writer = & $find 'multitap_track_lanes_smoke'
  if (-not $writer) { & $ninja -C $tree -j $Parallel 'multitap_track_lanes_smoke' | Out-Null; $writer = & $find 'multitap_track_lanes_smoke' }
  if ($writer) { & $writer.FullName --write-fixtures $fixtures | Out-Null }
}
$arguments = @{
  multitap_resize_hold_smoke       = @($fixtures)
  multitap_thumbnail_engine_smoke  = @($fixtures)
  multitap_client_clipboard_smoke  = @((Join-Path $scratch 'run-clipboard'))
  multitap_earlier_ends_test       = @('--live')
}
# A GitHub machine has no graphics card; the parts that need one are counted as not measured there.
if ($PathTools) { $arguments.multitap_lossless_engine_smoke = @('--without-card') }
# The texts these tests expect are the Korean ones.
$env:MULTITAP_UI_LANGUAGE = 'ko'
# A normal user has no right to a window station of its own; the parts on the real clipboard are run by hand.
$env:MULTITAP_CLIPBOARD_QA_SUBSTITUTED_ONLY = '1'
# Without a build the programs of an earlier one would run and could all pass: that is not a pass of this source.
$ok = 0; $failed = @(); if ($buildCode) { $failed += 'the build' }
foreach ($name in $names) {
  $exe = & $find $name
  if (-not $exe) { $failed += $name; '{0,-42} {1}' -f $name, 'not built'; continue }
  $out = Join-Path $scratch "$name.out"; $err = Join-Path $scratch "$name.err"
  $start = @{ FilePath = $exe.FullName; WorkingDirectory = $scratch; PassThru = $true; NoNewWindow = $true; RedirectStandardOutput = $out; RedirectStandardError = $err }
  if ($arguments.ContainsKey($name)) { $start.ArgumentList = $arguments[$name] }
  $watch = [Diagnostics.Stopwatch]::StartNew()
  $process = Start-Process @start
  $null = $process.Handle
  if ($process.WaitForExit($TimeoutSeconds * 1000)) { $process.WaitForExit(); $code = $process.ExitCode }
  else { Stop-Process -Id $process.Id -Force; $code = 'timeout' }
  if ($code -eq 0) { $ok++ } else { $failed += $name }
  $last = @(Get-Content -LiteralPath $out, $err -ErrorAction SilentlyContinue | Where-Object { $_ }) | Select-Object -Last 1
  if ($last -and $last.Length -gt 120) { $last = $last.Substring(0, 120) }
  '{0,-42} {1,-10} {2,6:n1}s  {3}' -f $name, $code, $watch.Elapsed.TotalSeconds, $last
}
Remove-Item Env:\MULTITAP_CLIPBOARD_QA_SUBSTITUTED_ONLY, Env:\MULTITAP_UI_LANGUAGE
foreach ($name in $notRun.Keys) { "not run: $name ($($notRun[$name]))" }
if ($product) {
  $same = (Get-FileHash -LiteralPath $product.FullName).Hash -eq $before
  "Multitap.exe unchanged: $same"
  if (-not $same) { $failed += 'Multitap.exe changed' }
}
"ran $($names.Count), passed $ok, failed $($failed.Count)$(if ($failed.Count) { ': ' + ($failed -join ', ') })"
exit $failed.Count
