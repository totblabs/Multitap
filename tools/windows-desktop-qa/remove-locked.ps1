# From run.ps1 (-RemoveLocked): this machine is a PC of the server's, or with -LockVm a VM of a made-up Proxmox. The Host is removed while Windows stays
# locked, twice: after the lock ended a stream, whose layout the Host can put back at an open desktop only, and under a stream that goes on and shows the
# lock screen on the Host's own display, the only one that is on. Nothing of the Host may be left either time (up to 1.1.124 its display, the driver and
# the certificate stayed, 53137950597), and the machine's own display is on, in the size it had before the Host came. After each of them Windows is opened
# and the Host is installed again; run.ps1 removes the last one with Windows open. With -Before an earlier Host is the first one: what it leaves is
# told, not judged, and the removal with Windows open has to take that away too.
. (Join-Path $here 'lock-tools.ps1')
function Get-OwnDisplay { $shown = @(Get-Displays); if ($shown.Count -ne 1 -or "$shown" -notlike "* $ownSize at 0,0 first") { throw "not the machine's own display in $ownSize`: $($shown -join ', ')" }; $shown }
function Remove-Locked([string]$log, [bool]$judge) {
  $v = Remove-Host $log; if (-not $v.locked -or -not (Test-Locked)) { throw "Windows was not locked: $($v | ConvertTo-Json -Compress -Depth 5)" }
  if ($v.exit -ne 0 -or ($v.left.Count -and $judge)) { throw ($v | ConvertTo-Json -Compress -Depth 5) }
  [ordered]@{ exit = $v.exit; seconds = $v.seconds; judged = $judge; left = $v.left; cleanup = $v.cleanup; display = Get-OwnDisplay }
}
# The Host keeps its registration over a removal (host_removal.hpp), so the server has it back without another approval.
function Install-Again([string]$when) {
  $null = Step "open$when" { Away-And-Back { Start-Sleep 3 }; $null = Wait-For 'Windows to be open' 30 { -not (Test-Locked) }; Start-Sleep 5; Get-OwnDisplay }
  $null = Step "install$when" { Install-Host $Installer }; $null = Step "window$when" { Open-Settings }; $null = Step "finish$when" { Finish-Host }
  Get-Process MultitapHostSettings -ErrorAction SilentlyContinue | Stop-Process -Force
  $null = Step "host$when" { $state = Wait-For 'the Host at the server again' 90 { $v = Invoke-RestMethod "$control/state"; if ($v.host.connected -and $v.host.capabilities.streaming) { $v } }; [ordered]@{ monitors = @($state.host.capabilities.monitors).Count; displays = Get-Displays } }
}
Get-Process MultitapHostSettings -ErrorAction SilentlyContinue | Stop-Process -Force
# The lock asks for Ctrl+Alt+Del, as a server's does by itself: nobody can open it in the stream, and it ends.
$null = Step 'lockedStream' { Set-OwnPassword $lockWord; Set-AskForKeys $true; $ready = Look-At 'ready' 'ready' ''; [ordered]@{ displays = Get-Displays; ready = $ready; stream = Look-At 'removed' 'sas' '' } }
# The test picture lies over every other window, also over Host settings below. A moment for the Host after the lock.
if (-not $screen.HasExited) { Stop-Process -Id $screen.Id -Force }; Start-Sleep 5
$null = Step 'lockedLeft' { Get-LayoutLeft }; $null = Step 'removeLocked' { Remove-Locked 'remove-locked.log' (-not $Before) }; Install-Again 'Again'
if (-not $Before) {
  # Without Ctrl+Alt+Del the stream goes on (lock-screen.mjs 'watch'). It sees the test picture first, as every stream of that script.
  $looking = $null; $null = Step 'watchedLock' {
    Set-AskForKeys $false; $script:screen = Hold (Start-Process powershell.exe -ArgumentList '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$here\screen.ps1`"", '-Out', "`"$Out`"" -PassThru -WindowStyle Hidden -RedirectStandardError (Join-Path $Out 'screen-errors.txt')); Start-Sleep 3
    # A Host that was just installed offers two displays, a stream of one picture wants one.
    $ready = Look-At 'readyagain' 'ready' ''
    $env:LOCK_WATCH_MS = '120000'; $script:looking = Hold (Start-Process node -ArgumentList "`"$here\lock-screen.mjs`"", $origin, $control, "`"$Out`"", 'under,watch', 'watched' -PassThru -WindowStyle Hidden -RedirectStandardOutput (Join-Path $Out 'watched.txt')); $env:LOCK_WATCH_MS = ''
    $null = Wait-For 'the lock screen in the stream' 90 { $looking.HasExited -or (@(Get-Content (Join-Path $Out 'watched.txt') -ErrorAction SilentlyContinue) -match ' looking ') }
    if ($looking.HasExited) { throw "the viewer ended: $(Get-Content (Join-Path $Out 'watched.txt') -Raw)" }
    $v = Get-LayoutLeft; if ("$($v.displays)" -notlike '* 1600x900 at 0,0 first') { throw "not the Host's display alone: $($v.displays -join ', ')" }; [ordered]@{ ready = $ready; state = $v }
  }
  $null = Step 'removeWatched' { Remove-Locked 'remove-watched.log' $true }
  if ($looking -and -not $looking.WaitForExit(60000)) { Stop-Process -Id $looking.Id -Force }; if (-not $screen.HasExited) { Stop-Process -Id $screen.Id -Force }; Install-Again 'Last'
}
Set-AskForKeys $false
