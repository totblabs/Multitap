# minutes: 150
# modern standby
# Does the clock (LockApp) lie down over the desktop when the display goes off, although nothing is locked, and what takes it away? A stream that starts then
# would begin with it. Once for each of: Windows' own values (DelayLockInterval 900, sign in on waking 1), only the one changed, only the other, both as the
# switch "Don't lock automatically" writes them, no value at all. Then with the switch for an hour, as somebody who connects later finds it.
. "$here\keep.ps1"; Install-TheHost -Only; if (-not (Use-TrialHost)) { Say 'this job needs the unreleased Host'; return 1 }
Start-Audit; Say "keep awake: $(Ask-Host @{ action = 'setKeepAwake'; enabled = $true })"; & powercfg.exe /change monitor-timeout-ac 1; Save-Keep start (Get-Keep); Say-Power; $since = Get-Date; $script:told = @()
function Set-Both([string]$delay, [int]$waking) {
  if ($delay) { & reg.exe add 'HKCU\Control Panel\Desktop' /v DelayLockInterval /t REG_DWORD /d $delay /f | Out-Null } else { Remove-ItemProperty $desk DelayLockInterval -ErrorAction SilentlyContinue }
  foreach ($kind in '/setacvalueindex', '/setdcvalueindex') { & powercfg.exe $kind SCHEME_CURRENT SUB_NONE CONSOLELOCK $waking }; & powercfg.exe /setactive SCHEME_CURRENT }
# One round from a clean desktop: the display goes off after a minute, half a minute more, then the inputs, each with a look at what it did.
function Round([string]$tag, [string]$inputs, [int]$dark = 95) {
  if (Get-Locked) { Open-Lock }; Look "$tag-clean" 'click,w2,ctrl,w2,esc,w1,win'; $steps = @("w$dark", 'win', 'g', 'd') + @($inputs -split ' ' | ForEach-Object { $_; 'w4'; 'g' }) + 'win', 'd'
  Look $tag ($steps -join ',') -minutes ([int]($dark / 60) + 20); $log = @(Get-Content "C:\out\$tag-steps.log"); $seen = ''; $now = 'no window seen'; $off = $false
  foreach ($line in $log) { if ($line -match '\+\d+ ms: (\w+); display (\w+); (\w+) \| (nothing in front|front \S+ \[[^\]]+\] ''[^'']*'')') { $now = "$($Matches[1]), display $($Matches[2]), $($Matches[3]), $($Matches[4])" } elseif ($line -match '^\S+ (move|shift|ctrl|click|space|f24): ') { $seen += "`n    before $($Matches[1]): $now" } }
  $text = "$tag (DelayLockInterval $(Read-Value $desk DelayLockInterval), sign in on waking $((Get-Keep)["plan $((Get-Keep)['plan in use']) sign in on waking AC"])):$seen`n    at the end: $now"; Say $text; $script:told += $text }
Round 'windows' 'move shift ctrl click'
Set-Both '0xffffffff' 1; Round 'only-delay' 'move shift ctrl click'
Set-Both '900' 0; Round 'only-waking' 'move shift ctrl click'
Set-Both '' 1; Round 'no-value' 'move shift ctrl click'
Set-Both '900' 1; Check-Same start 'the start made again'
Set-Switch $true 'on'; Say-Keep 'with the switch on:' (Get-Keep -Explicit)
Round 'switch' 'move shift ctrl click'; Round 'switch-ctrl' 'ctrl'; Round 'switch-click' 'click'; Round 'switch-hour' 'move shift ctrl click' 3700
Set-Switch $false 'off'; Check-Same start 'switched off, every value is as at the start'; Round 'windows-click' 'click'; Round 'windows-ctrl' 'ctrl'
Say "together:`n$($script:told -join "`n")"; Say-Events $since; [int](Test-Path C:\out\failed.txt)
