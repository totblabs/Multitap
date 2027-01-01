# The rule of run.ps1's step 'remove', run as it stands there with made-up answers of the removal; nothing is installed or removed here.
# A Windows that stays locked keeps the Host's display, its driver and its certificate, and nothing else of it may be left.
$ErrorActionPreference = 'Stop'
$script = [Management.Automation.Language.Parser]::ParseFile((Join-Path $PSScriptRoot 'run.ps1'), [ref]$null, [ref]$null)
$step = $script.Find({ param($a) $a -is [Management.Automation.Language.CommandAst] -and $a.GetCommandName() -eq 'Step' -and $a.CommandElements[1].Extent.Text -eq "'remove'" }, $true)
$rule = [scriptblock]::Create($step.CommandElements[2].Extent.Text.Trim().TrimStart('{').TrimEnd('}'))
Add-Type -AssemblyName System.Windows.Forms
function Remove-Host { $answer }
$locked = '{"ok":true,"error":7,"stage":3}'; $own = [ordered]@{ displays = @('ROOT\DISPLAY\0000'); certificate = @('Root', 'TrustedPublisher'); driver = 1 }; $wrong = 0
foreach ($case in @(
    @('a clean removal', $true, $false, 0, '{"ok":true,"error":0,"stage":0}', @{}, $true), @('a Windows that stays locked', $true, $false, 0, $locked, $own, $true),
    @('a service left there', $true, $false, 0, $locked, ($own + @{ service = 'Running' }), $false), @('files left there', $true, $false, 0, $locked, @{ files = @('C:\Program Files\Multitap\Host\MultitapHost.exe') }, $false), @('a program left there', $true, $false, 0, $locked, ($own + @{ programs = @('1 session 0') }), $false),
    @('the setup''s own failure there', $true, $false, 1603, $locked, $own, $false), @('the display left for another reason', $true, $false, 0, '{"ok":false,"error":31,"stage":3}', $own, $false),
    @('the display left at an open desktop', $true, $true, 0, $locked, $own, $false), @('and in a run without a lock', $false, $false, 0, $locked, $own, $false))) {
  $LockScreen = $case[1]; $unlocks = $case[2]; $answer = [ordered]@{ exit = $case[3]; seconds = 4; left = $case[5]; cleanup = $case[4] }
  try { $null = & $rule; $passed = $true } catch { if ("$_" -notlike '{"exit":*') { throw }; $passed = $false }
  if ($passed -ne $case[6]) { $wrong++ }; "$(if ($passed -eq $case[6]) { 'ok    ' } else { 'WRONG ' }) $($case[0]): $(if ($passed) { 'passes' } else { 'fails' })"
}
if ($wrong) { throw "$wrong wrong" }
