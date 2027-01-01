# The rule of run.ps1's step 'remove', run as it stands there with made-up answers of the removal; nothing is installed or removed here.
# Nothing of the Host may be left, with Windows open and with Windows locked (lock-screen.ps1, which leaves it locked).
$ErrorActionPreference = 'Stop'
$script = [Management.Automation.Language.Parser]::ParseFile((Join-Path $PSScriptRoot 'run.ps1'), [ref]$null, [ref]$null)
$step = $script.Find({ param($a) $a -is [Management.Automation.Language.CommandAst] -and $a.GetCommandName() -eq 'Step' -and $a.CommandElements[1].Extent.Text -eq "'remove'" }, $true)
$rule = [scriptblock]::Create($step.CommandElements[2].Extent.Text.Trim().TrimStart('{').TrimEnd('}'))
Add-Type -AssemblyName System.Windows.Forms
function Remove-Host { $answer }
$waits = '{"ok":false,"error":7,"stage":1}'; $clean = '{"ok":true,"error":0,"stage":1}'; $own = [ordered]@{ displays = @('ROOT\DISPLAY\0000'); certificate = @('Root', 'TrustedPublisher'); driver = 1 }; $wrong = 0
# What it is, a run of the lock screen, Windows locked at the removal, msiexec's answer, the record, what is left, whether it passes.
foreach ($case in @(
    @('a clean removal', $false, $false, 0, $clean, @{}, $true), @('a clean removal while locked', $true, $true, 0, $clean, @{}, $true),
    @('the display left while locked (up to Host 1.1.124)', $true, $true, 0, $waits, $own, $false), @('the same with Windows open', $false, $false, 0, $waits, $own, $false),
    @('only the certificate left while locked', $true, $true, 0, $clean, @{ certificate = @('Root') }, $false), @('a service left while locked', $true, $true, 0, $clean, @{ service = 'Running' }, $false),
    @('files left while locked', $true, $true, 0, $clean, @{ files = @('C:\Program Files\Multitap\Host\MultitapHost.exe') }, $false), @('a program left', $false, $false, 0, $clean, @{ programs = @('1 session 0') }, $false),
    @('the setup''s own failure', $true, $true, 1603, $clean, @{}, $false), @('a run of the lock screen that was not locked any more', $true, $false, 0, $clean, @{}, $false), @('a plain run that was locked', $false, $true, 0, $clean, @{}, $false))) {
  $LockScreen = $case[1]; $answer = [ordered]@{ exit = $case[3]; locked = $case[2]; seconds = 4; left = $case[5]; cleanup = $case[4] }
  try { $null = & $rule; $passed = $true } catch { if ("$_" -notlike '*{"exit":*') { throw }; $passed = $false }
  if ($passed -ne $case[6]) { $wrong++ }; "$(if ($passed -eq $case[6]) { 'ok    ' } else { 'WRONG ' }) $($case[0]): $(if ($passed) { 'passes' } else { 'fails' })"
}
if ($wrong) { throw "$wrong wrong" }
