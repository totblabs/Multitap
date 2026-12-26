# Runs in the session of the second person (second-person.ps1) and does what the first one asks, one script after another.
# Its screen, mouse and keyboard are this session's own. A picture of its screen after each goes to <Box>\steps.
param([Parameter(Mandatory)][string]$Box)
$ErrorActionPreference = 'Stop'; $Out = Join-Path $Box 'steps'; $windows = @{ second = $true }; $null = New-Item -ItemType Directory -Force $Out
Start-Transcript (Join-Path $Box 'worker.txt') | Out-Null
try {
  $here = $PSScriptRoot; $origin = 'http://127.0.0.1:8080'; $control = 'http://127.0.0.1:8181'
  . (Join-Path $here 'steps.ps1'); . (Join-Path $here '..\windows-app-qa\app.ps1'); . (Join-Path $here 'files.ps1'); . (Join-Path $here 'explorer.ps1')
  $b = [Windows.Forms.Screen]::PrimaryScreen.Bounds; [IO.File]::WriteAllText((Join-Path $Box 'ready'), "$env:USERNAME in session $((Get-Process -Id $PID).SessionId), $($b.Width)x$($b.Height), level $([ProbeDrag]::Level($PID)), $((Get-CimInstance Win32_VideoController | ForEach-Object Name) -join ' and ')")
  for ($n = 1; -not (Test-Path (Join-Path $Box 'stop')); ) {
    $file = Join-Path $Box "ask\$n.json"; if (-not (Test-Path $file)) { Start-Sleep -Milliseconds 50; continue }
    $ask = Get-Content $file -Raw -Encoding UTF8 | ConvertFrom-Json; $answer = [ordered]@{ value = $null; error = $null; ms = 0 }; $at = Get-Date
    try { $with = @($ask.with); $answer.value = & ([scriptblock]::Create($ask.run)) @with } catch { $answer.error = "$_ ($($_.InvocationInfo.PositionMessage -replace '\s+', ' '))" }
    $answer.ms = [int]((Get-Date) - $at).TotalMilliseconds; $null = Save-Screen ('{0:000}' -f $n); $to = Join-Path $Box "answer\$n.json"
    [IO.File]::WriteAllText("$to.tmp", (ConvertTo-Json $answer -Depth 6)); Move-Item "$to.tmp" $to; $n++
  }
} catch { [IO.File]::WriteAllText((Join-Path $Box 'worker-error.txt'), "$_ $($_.InvocationInfo.PositionMessage)"); throw } finally { Stop-Transcript | Out-Null }
