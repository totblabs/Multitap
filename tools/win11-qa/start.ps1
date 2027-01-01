# The first thing this Windows runs at its first sign-in, elevated, at the desktop of the account "user" (no password); and again after each restart
# that a job asks for (Again). A job is job-<name>.ps1: it is run in here, sees $Phase ('' the first time), and its last output is its exit code.
param([string]$Phase = '')
$ErrorActionPreference = 'Continue'; $ProgressPreference = 'SilentlyContinue'; $base = 'http://10.0.2.2:8000'
function Say([string]$text) { try { Invoke-RestMethod -Method Post "$base/say" -Body ([Text.Encoding]::UTF8.GetBytes($text)) -ContentType 'text/plain; charset=utf-8' | Out-Null } catch { } }
function Send([string]$file, [string]$name) { try { Invoke-RestMethod -Method Put "$base/$name" -InFile $file -ContentType 'application/octet-stream' | Out-Null } catch { Say "could not send $name $_" } }
# The machine's own keyboard (names of QEMU: spc, ret, ctrl, a), and its sleep: '!wake@60' wakes it 60 s after the next time it goes to sleep, '!power' is its power button, '!plug' and '!unplug' a USB headset that is put in and pulled out, '!reset' takes its power away for a moment, 'shift@480' a key after 480 s.
function Press([string]$keys) { Invoke-RestMethod -Method Post "$base/press" -Body $keys -ContentType 'text/plain' | Out-Null }
# The rest of the job after the next start of this Windows, with $Phase set; Again restarts it for that.
function Register-Again([string]$next) {
  $a = New-ScheduledTaskAction -Execute powershell.exe -Argument "-NoProfile -ExecutionPolicy Bypass -File C:\start.ps1$(if ($next) { " -Phase $next" })"
  Register-ScheduledTask -TaskName again -Action $a -Trigger (New-ScheduledTaskTrigger -AtLogOn -User $env:USERNAME) -Principal (New-ScheduledTaskPrincipal -UserId $env:USERNAME -LogonType Interactive -RunLevel Highest) -Settings (New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Hours 8)) -Force | Out-Null }
function Again([string]$next) { Say "restarting $next"; Register-Again $next; Stop-Transcript | Out-Null; Restart-Computer -Force; Start-Sleep 900 }
Set-Location C:\; Unregister-ScheduledTask -TaskName again -Confirm:$false -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force C:\work, C:\out | Out-Null; Set-Location C:\work; Start-Transcript C:\out\transcript.txt -Append | Out-Null; $code = 1
$v = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion'; Say "Windows $($v.ProductName) $($v.DisplayVersion) $($v.CurrentBuild).$($v.UBR) as $env:USERNAME, elevated $(([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole('Administrators')) $Phase"
try {
  # The first sign-in: Microsoft's evaluation turns itself off every hour until it is activated, and Windows' "preparing your PC" lies over everything for
  # some minutes, over the lock screen too. Then a restart, and the job begins after an automatic sign-in like any other.
  if (-not (Test-Path C:\work\ready)) {
    for ($i = 0; $i -lt 3; $i++) { $told = (& cscript.exe //nologo C:\Windows\System32\slmgr.vbs /ato) -join ' '; if ($told -match 'success') { break }; Start-Sleep 10 }; Say "activation: $told $((& cscript.exe //nologo C:\Windows\System32\slmgr.vbs /xpr) -join ' ')"
    Invoke-WebRequest -UseBasicParsing "$base/repo.zip" -OutFile repo.zip; Expand-Archive repo.zip C:\work\repo -Force; Invoke-WebRequest -UseBasicParsing "$base/job.ps1" -OutFile job.ps1
    $from = Get-Date; Start-Sleep 20; while ((Get-Process FirstLogonAnim -ErrorAction SilentlyContinue) -and ((Get-Date) - $from).TotalMinutes -lt 8) { Start-Sleep 2 }; Say "the first sign-in was over after $([int]((Get-Date) - $from).TotalSeconds) s, $(@(Get-Process FirstLogonAnim -ErrorAction SilentlyContinue).Count) of its pictures left"
    New-Item C:\work\ready | Out-Null; Again ''
  }
  for ($i = 0; $i -lt 60 -and -not (Get-Process explorer -ErrorAction SilentlyContinue); $i++) { Start-Sleep 1 }; Start-Sleep 20
  . C:\work\repo\tools\win11-qa\tools.ps1
  $code = & { . C:\work\job.ps1 } | Select-Object -Last 1 } catch { Say "ERROR $_ $($_.ScriptStackTrace)"; $code = 1 }
Stop-Transcript | Out-Null; Compress-Archive C:\out\* C:\out.zip -Force; Send C:\out.zip out.zip; Invoke-RestMethod -Method Post "$base/done" -Body "$code" -ContentType 'text/plain'
