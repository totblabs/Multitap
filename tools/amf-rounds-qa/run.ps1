# AmfRounds.exe on one of GitHub's machines: each case by itself, as it is or with full page heap. run.ps1 <folder with the programs> <out> [-Heap]
# The made-up amfrt64.dll goes into System32, and two settings of Windows are made for AmfRounds.exe alone (dumps, page heap): on a machine that is thrown away only.
param([Parameter(Mandatory)][string]$Programs, [Parameter(Mandatory)][string]$Out, [switch]$Heap, [int]$Seed = 1, [double]$Part = 1)
$ErrorActionPreference = 'Stop'; if ($env:MULTITAP_THROWAWAY_MACHINE -ne 'yes' -or $env:GITHUB_ACTIONS -ne 'true') { throw 'only on a machine of GitHub' }
$runtime = "$env:SystemRoot\System32\amfrt64.dll"; if (Test-Path $runtime) { throw 'this machine has a runtime of AMD' }
$Out = (New-Item -ItemType Directory -Force $Out).FullName; $dumps = (New-Item -ItemType Directory -Force "$Out\dumps").FullName; $exe = (Resolve-Path "$Programs\AmfRounds.exe").Path; Copy-Item "$Programs\amfrt64.dll" $runtime
$wer = 'HKLM:\SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps\AmfRounds.exe'; $options = 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion\Image File Execution Options\AmfRounds.exe'; $began = Get-Date; $died = @(); $cdb = "${env:ProgramFiles(x86)}\Windows Kits\10\Debuggers\x64\cdb.exe"
New-Item $wer -Force | Out-Null; New-ItemProperty $wer DumpFolder -Value $dumps -PropertyType ExpandString -Force | Out-Null; New-ItemProperty $wer DumpCount -Value 10 -PropertyType DWord -Force | Out-Null; New-ItemProperty $wer DumpType -Value 2 -PropertyType DWord -Force | Out-Null
if ($Heap) { New-Item $options -Force | Out-Null; New-ItemProperty $options GlobalFlag -Value '0x02000000' -PropertyType String -Force | Out-Null; New-ItemProperty $options PageHeapFlags -Value '0x3' -PropertyType String -Force | Out-Null }
function Start-Case([string]$name, [int]$seconds, [int]$seed) {
  Write-Host "`n== $name, $seconds s, seed $seed, $(if ($Heap) { 'full page heap' } else { 'heap as usual' })"; $had = @(Get-ChildItem $dumps -Filter *.dmp).Count; $from = Get-Date
  $p = Start-Process $exe $name, $seconds, $seed -PassThru -NoNewWindow -RedirectStandardOutput "$Out\$name-$seed.txt" -RedirectStandardError "$Out\$name-$seed.err.txt"; $null = $p.Handle
  if (-not $p.WaitForExit(($seconds + 240) * 1000)) { $p.Kill(); Write-Host "$name did not end: stopped here"; $script:died += "$name-$seed STOOD" }
  $code = '0x{0:X8}' -f $p.ExitCode; Get-Content "$Out\$name-$seed.txt" | Write-Host; Write-Host "$name ended with $code"; if ($p.ExitCode -lt 0 -or $p.ExitCode -eq 3) { $script:died += "$name-$seed $code" }; if ($p.ExitCode -ge 0) { return }
  Start-Sleep 3; Get-WinEvent -FilterHashtable @{ LogName = 'Application'; Id = 1000; StartTime = $from } -ErrorAction SilentlyContinue | ForEach-Object { Write-Host "event 1000: $($_.Message -replace '\s+', ' ')" }
  $new = @(Get-ChildItem $dumps -Filter *.dmp | Sort-Object LastWriteTime); Write-Host "dumps: $($new.Count - $had) more"; if ($name -eq 'boom' -or $new.Count -eq $had -or -not (Test-Path $cdb)) { return }
  & $cdb -z $new[-1].FullName -y "$Programs;srv*$env:RUNNER_TEMP\symbols*https://msdl.microsoft.com/download/symbols" -lines -c '.ecxr; r; kn 40; ~*kn 14; q' 2>&1 | Set-Content "$Out\$name-$seed.stack.txt"
  $lines = Get-Content "$Out\$name-$seed.stack.txt"; $at = ($lines | Select-String '^ # Child-SP' | Select-Object -First 1).LineNumber; if ($at) { $lines[($at - 20)..($at + 34)] | Write-Host } }
try {
  Get-CimInstance Win32_VideoController | ForEach-Object { Write-Host "display: $($_.Name) $($_.CurrentHorizontalResolution)x$($_.CurrentVerticalResolution)" }; Write-Host "hash $((Get-FileHash $exe).Hash), runtime $((Get-FileHash $runtime).Hash)"
  Start-Case boom 1 1; if (-not @(Get-ChildItem $dumps -Filter *.dmp).Count) { throw 'this machine keeps no dump: it could show nothing' }; Get-ChildItem $dumps -Filter *.dmp | Remove-Item -Force; $died = @()
  foreach ($one in @('order', 600), @('held', 200), @('cancel', 200), @('warm', 200), @('other', 200), @('mix', 200), @('late', 30), @('left', 30)) { Start-Case $one[0] ([int]($one[1] * $Part)) $Seed }
} finally {
  Remove-Item $wer -Recurse -Force -ErrorAction SilentlyContinue; Remove-Item $options -Recurse -Force -ErrorAction SilentlyContinue; Remove-Item $runtime -Force -ErrorAction SilentlyContinue
  Write-Host "`nthe settings and the runtime are gone again: $(-not (Test-Path $wer) -and -not (Test-Path $options) -and -not (Test-Path $runtime))"; Get-ChildItem $dumps -Filter *.dmp | Sort-Object LastWriteTime | Select-Object -Skip 3 | Remove-Item -Force }
Get-ChildItem $Out -Filter *.txt | Where-Object Name -notmatch 'err|stack' | ForEach-Object { Select-String -Path $_.FullName -Pattern '^(RESULT|DIED|NOT TRIED)' | ForEach-Object { Write-Host $_.Line } }
Write-Host "`n$(if ($died.Count) { "not well: $($died -join '; ')" } else { 'every case came to its end' })"; exit [int][bool]$died.Count
