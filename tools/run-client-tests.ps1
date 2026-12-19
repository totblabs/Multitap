# Runs every Dart test of the app (apps\windows_client\test) in four groups that do not depend on each other,
# two at a time. One run of all files took 10-12 minutes; two groups side by side take about half of it and
# keep the PC within its memory (a third beside them did not, 2026-12-19: 1 GB free).
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\run-client-tests.ps1 -LogRoot .artifacts\gh-<NNNN>
# -Only <regex> picks files by name, for a quick look; a release runs all of them.
# -Group runs only those of the four groups (one machine for each, .github/workflows/app-tests.yml).
# -ToolRoot names the .tools folder when this checkout has none of its own (a git worktree).
# Every test file is in exactly one group; the count is checked against the folder. A group is not run again when
# it fails. Exit code: the number of groups that failed. The last line gives the totals of all groups.
param(
  [Parameter(Mandatory)][string]$LogRoot,
  [string]$Only = '',
  [string]$ToolRoot = '',
  [ValidateRange(0, 3)][int[]]$Group = (0, 1, 2, 3),
  [ValidateRange(1, 4)][int]$Parallel = 2,
  [ValidateRange(1, 8)][int]$Concurrency = 3
)
$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..'))
$app = Join-Path $root 'apps\windows_client'
$flutter = Join-Path $(if ($ToolRoot) { $ToolRoot } else { Join-Path $root '.tools' }) 'flutter\bin\flutter.bat'
$logs = [IO.Path]::GetFullPath((Join-Path $root $LogRoot))
foreach ($p in $app, $flutter, $logs) { if (-not (Test-Path -LiteralPath $p)) { throw "missing: $p" } }

$all = @(Get-ChildItem -LiteralPath (Join-Path $app 'test') -Recurse -Filter '*_test.dart' | Where-Object { -not $Only -or $_.Name -match $Only })
if (-not $all.Count) { throw 'no test file found' }
# TEST_GROUP only gives each group its own compiler cache (flutter names that file by the defines); no test reads it.
# The largest files first, dealt out back and forth: the groups take about as long as each other.
$files = @($all | Sort-Object -Property @{ Expression = 'Length'; Descending = $true }, FullName)
$groups = @(@(), @(), @(), @())
for ($i = 0; $i -lt $files.Count; ++$i) {
  $g = $i % 8; if ($g -gt 3) { $g = 7 - $g }
  $groups[$g] += $files[$i].FullName.Substring($app.Length + 1).Replace('\', '/')
}
if (($groups | ForEach-Object { $_.Count } | Measure-Object -Sum).Sum -ne $all.Count) { throw 'a test file is in no group' }

$started = Get-Date
$running = @(); $done = @()
for ($n = 0; $n -lt $groups.Count; ++$n) {
  if (-not $groups[$n].Count -or $Group -notcontains $n) { continue }
  while (@($running | Where-Object { -not $_.process.HasExited }).Count -ge $Parallel) { Start-Sleep -Seconds 1 }
  $log = Join-Path $logs "app-tests-$n.log"
  # flutter.bat goes through cmd, whose line ends at 8,191 characters: the names are read from a file instead.
  $runner = Join-Path $logs "app-tests-$n.ps1"
  $list = Join-Path $logs "app-tests-$n.txt"
  [IO.File]::WriteAllLines($list, [string[]]$groups[$n])
  $line = ($groups[$n] -join ' ')
  if ($line.Length -gt 7600) { throw "group $n is too long for one command line ($($line.Length))" }
  [IO.File]::WriteAllText($runner, "Set-Location -LiteralPath '$app'`r`n`$files = @(Get-Content -LiteralPath '$list')`r`n& '$flutter' test --no-pub --reporter=compact --concurrency=$Concurrency --dart-define=TEST_GROUP=$n @files *> '$log'`r`nexit `$LASTEXITCODE`r`n")
  $process = Start-Process powershell -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$runner`"" -WindowStyle Hidden -PassThru
  $null = $process.Handle
  $running += @{ group = $n; process = $process; log = $log; started = Get-Date }
  # The first one writes build\unit_test_assets when an asset changed; the next starts once that is over.
  $until = (Get-Date).AddSeconds(90)
  while (-not $process.HasExited -and (Get-Date) -lt $until) {
    if ((Test-Path -LiteralPath $log) -and (Get-Item -LiteralPath $log).Length -gt 0) { break }
    Start-Sleep -Milliseconds 500
  }
}
$failed = 0; $passed = 0; $skipped = 0; $bad = 0
foreach ($run in $running) {
  $run.process.WaitForExit()
  $code = $run.process.ExitCode
  $text = [IO.File]::ReadAllText($run.log).Replace("`r", "`n")
  $totals = [regex]::Matches($text, '(?m)^\d+:\d+ \+(\d+)(?: ~(\d+))?(?: -(\d+))?:')
  $last = if ($totals.Count) { $totals[$totals.Count - 1] } else { $null }
  if ($last) { $passed += [int]$last.Groups[1].Value; if ($last.Groups[2].Success) { $skipped += [int]$last.Groups[2].Value }; if ($last.Groups[3].Success) { $bad += [int]$last.Groups[3].Value } }
  if ($code -ne 0 -or -not $last) { ++$failed }
  "group $($run.group): exit $code, $(if ($last) { $last.Value.TrimEnd(':') } else { 'no result' })"
  [regex]::Matches($text, '(?m)^\d+:\d+ .*\[E\]$') | ForEach-Object { "  $($_.Value)" } | Select-Object -Unique -First 12
}
"app tests: $(($Group | ForEach-Object { $groups[$_].Count } | Measure-Object -Sum).Sum) of $($all.Count) files, $passed passed, $skipped skipped, $bad failed, groups failed $failed, $([int]((Get-Date) - $started).TotalSeconds) s"
exit $failed
