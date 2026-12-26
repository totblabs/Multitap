param([Parameter(Mandatory)][string]$Out)
$ErrorActionPreference = 'Stop'; $here = Join-Path $PSScriptRoot '..\..\windows-desktop-qa'; $here = (Resolve-Path $here).Path; $null = New-Item -ItemType Directory -Force $Out; $Out = (Resolve-Path $Out).Path; $windows = 'try'; $origin = ''; $control = ''
. (Join-Path $here 'steps.ps1'); . (Join-Path $here '..\windows-app-qa\app.ps1'); . (Join-Path $here 'files.ps1'); . (Join-Path $here 'explorer.ps1'); . (Join-Path $here 'second-person.ps1')
[ProbeView]::LargestScreen()
try {
  $ok = Step 'second' { Start-Second (Join-Path $Out 'second') }
  if ($ok) {
    $null = Step 'mice' { [ProbeDrag]::Move(30, 40); $there = In-Second { [ProbeDrag]::Move(700, 500); Start-Sleep -Milliseconds 200; [ProbeDrag]::At() }; [ordered]@{ here = [ProbeDrag]::At(); there = $there } }
    $null = Step 'folders' { In-Second { [ProbeFiles]::Fill('C:\Users\Public\a\one.txt', 2000, 1); $null = New-Item -ItemType Directory -Force 'C:\Users\Public\b'; $script:a = Open-Folder 'C:\Users\Public\a' 0 0 700 400; $script:b = Open-Folder 'C:\Users\Public\b' 720 0 700 400; Start-Sleep 2; @(Item-Place $script:a 'one.txt') + @(Free-Place $script:b) } }
    $null = Step 'drag' { In-Second { $f = Item-Place $script:a 'one.txt'; $t = Free-Place $script:b; [ProbeDrag]::Take($f[0], $f[1], $t[0], $t[1]); [ProbeDrag]::Release(); Wait-For 'the file' 10 { Test-Path 'C:\Users\Public\b\one.txt' } } }
    $null = Step 'keys' { In-Second { $null = Start-Process notepad.exe; Start-Sleep 3; [Probe.Keys]::Type('typed there'); Start-Sleep 1; [Probe.Over]::Front() } }
  }
  $null = Step 'sessions' { (& query.exe session) -replace '\s+', ' ' }
} finally { End-Second; Copy-Item "$env:LOCALAPPDATA\Temp\*mstsc*" $Out -ErrorAction SilentlyContinue }
if ($failed) { exit 1 }
