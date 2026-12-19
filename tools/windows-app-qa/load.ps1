# Which programs take the processor, every two seconds (run.ps1 starts this): <out>\load.txt
param([Parameter(Mandatory)][string]$Out)
$file = Join-Path $Out 'load.txt'; $last = @{}; $cores = [Environment]::ProcessorCount; $at = Get-Date
while ($true) {
  Start-Sleep -Milliseconds 2000; $now = Get-Date; $span = ($now - $at).TotalSeconds; $at = $now; $rows = @()
  foreach ($p in Get-Process) { $cpu = $p.CPU; if ($null -eq $cpu) { continue }; $key = $p.Id; if ($last.ContainsKey($key)) { $took = ($cpu - $last[$key]) / $span / $cores * 100; if ($took -ge 3) { $rows += [pscustomobject]@{ n = $p.ProcessName; id = $p.Id; pct = [int]$took; pri = $p.BasePriority; th = $p.Threads.Count } } }; $last[$key] = $cpu }
  $total = [int]($rows | Measure-Object pct -Sum).Sum; "$($now.ToUniversalTime().ToString('HH:mm:ss.fff')) after $([Math]::Round($span, 1)) s, $total %: " + (($rows | Sort-Object pct -Descending | Select-Object -First 6 | ForEach-Object { "$($_.n)($($_.id)) $($_.pct) % priority $($_.pri) threads $($_.th)" }) -join ', ') | Add-Content $file -Encoding UTF8
}
