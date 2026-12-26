# A second person on this machine: an account of its own that signs in over Remote Desktop from here to here, so that it has
# a screen, a mouse and a keyboard of its own beside those of the first one. The app then runs there and shows this desktop, and the
# mouse at the PC is another one than the mouse on the desktop, as it is for people. Only on a machine made for tests
# (the caller has checked MULTITAP_THROWAWAY_MACHINE): it opens Remote Desktop, for this machine's own address.
#   . second-person.ps1; Start-Second <folder>; In-Second { param($a) ... } $a; End-Second
# What runs in the second session is second-worker.ps1: it takes the scripts this side gives it, one after another.
$second = [ordered]@{ box = $null; id = 0; name = 'probe-viewer'; count = 0 }
Add-Type -Namespace Probe -Name Client -MemberDefinition '[DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr window, IntPtr after, int x, int y, int w, int h, uint flags);'
function Set-Value([string]$key, [string]$name, $value) { if (-not (Test-Path $key)) { $null = New-Item $key -Force }; $null = New-ItemProperty $key $name -Value $value -PropertyType DWord -Force }
function Start-Second([string]$box, [int]$width = 1600, [int]$height = 900) {
  $second.box = $box; $null = New-Item -ItemType Directory -Force $box, "$box\ask", "$box\answer"
  # Nothing of a first sign-in may stand in front of the desktop.
  Set-Value 'HKLM:\SOFTWARE\Policies\Microsoft\Windows\OOBE' DisablePrivacyExperience 1; Set-Value 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Policies\System' EnableFirstLogonAnimation 0
  Set-Value 'HKLM:\SOFTWARE\Policies\Microsoft\Windows\Server\ServerManager' DoNotOpenAtLogon 1; Set-Value 'HKLM:\SOFTWARE\Policies\Microsoft\Edge' HideFirstRunExperience 1
  $word = 'Pv-' + [guid]::NewGuid().ToString('N').Substring(0, 14) + '-3'; $null = New-LocalUser -Name $second.name -Password (ConvertTo-SecureString $word -AsPlainText -Force) -PasswordNeverExpires
  foreach ($group in 'S-1-5-32-545', 'S-1-5-32-555') { Add-LocalGroupMember -SID $group -Member $second.name }
  & icacls.exe $box /grant "$($second.name):(OI)(CI)M" /t | Out-Null; & icacls.exe $PSScriptRoot\.. /grant "$($second.name):(OI)(CI)RX" /t /q | Out-Null
  $server = 'HKLM:\SYSTEM\CurrentControlSet\Control\Terminal Server'; Set-Value $server fDenyTSConnections 0; Set-Value "$server\WinStations\RDP-Tcp" UserAuthentication 0; Set-Value 'HKCU:\Software\Microsoft\Terminal Server Client' AuthenticationLevelOverride 0
  # Remote Desktop would tie the two clipboards together by itself, beside the app: what is copied goes through the app only.
  Set-Value "$server\WinStations\RDP-Tcp" fDisableClip 1; Set-Value 'HKLM:\SOFTWARE\Policies\Microsoft\Windows NT\Terminal Services' fDisableClip 1
  Set-Service TermService -StartupType Manual; Start-Service TermService
  $null = Wait-For 'Remote Desktop to answer' 30 { $c = New-Object Net.Sockets.TcpClient; try { $c.Connect('127.0.0.1', 3389); $true } catch { $false } finally { $c.Dispose() } }
  & cmdkey.exe /generic:TERMSRV/127.0.0.2 /user:"$env:COMPUTERNAME\$($second.name)" /pass:$word | Out-Null
  $run = "-NoProfile -Sta -ExecutionPolicy Bypass -WindowStyle Hidden -File `"$PSScriptRoot\second-worker.ps1`" -Box `"$box`""
  $null = Register-ScheduledTask -TaskName 'probe-second' -Force -Action (New-ScheduledTaskAction -Execute powershell.exe -Argument $run) -Principal (New-ScheduledTaskPrincipal -UserId $second.name -LogonType Interactive) -Settings (New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit 0 -Priority 5)
  $second.client = Start-Process mstsc.exe -ArgumentList '/v:127.0.0.2', "/w:$width", "/h:$height" -PassThru
  # Its window goes behind the others, never down: a session whose window is minimized is not drawn.
  $second.id = Wait-For 'the second session' 90 { $line = @(& query.exe session 2>$null) -match "\s$($second.name)\s+(\d+)\s+Active"; if ($line -and "$line" -match "\s$($second.name)\s+(\d+)\s") { [int]$Matches[1] } }
  $null = Wait-For 'the desktop of the second session' 90 { Get-Process explorer -ErrorAction SilentlyContinue | Where-Object SessionId -eq $second.id }
  Send-Back; Start-ScheduledTask 'probe-second'; $null = Wait-For 'the worker in the second session' 60 { Test-Path "$box\ready" }
  [ordered]@{ session = $second.id; says = [IO.File]::ReadAllText("$box\ready") }
}
# The window that shows the second session: behind everything and beside the screen. The pointer of this session may never come over it: it
# would move the pointer of the other one.
function Send-Back { $w = $second.client; $w.Refresh(); if ($w.MainWindowHandle -ne 0) { [void][Probe.Client]::SetWindowPos($w.MainWindowHandle, [IntPtr]1, -3000, 0, 0, 0, 0x11) } }
# Runs a script there and gives back what it said. What it throws is thrown here.
function In-Second([scriptblock]$run, [object[]]$with = @(), [int]$seconds = 60) {
  $n = ++$second.count; $box = $second.box; $file = "$box\ask\$n.json"
  [IO.File]::WriteAllText("$file.tmp", (ConvertTo-Json @{ run = "$run"; with = @($with) } -Depth 6)); Move-Item "$file.tmp" $file
  $null = Wait-For "the second session (step $n)" $seconds { Test-Path "$box\answer\$n.json" }
  $answer = Get-Content "$box\answer\$n.json" -Raw -Encoding UTF8 | ConvertFrom-Json; if ($answer.error) { throw "in the second session: $($answer.error)" }; $answer.value
}
function End-Second {
  if ($second.id) { New-Item "$($second.box)\stop" -Force | Out-Null; Start-Sleep 1; & logoff.exe $second.id 2>$null }
  if ($second.client -and -not $second.client.HasExited) { Stop-Process -Id $second.client.Id -Force -ErrorAction SilentlyContinue }
  & cmdkey.exe /delete:TERMSRV/127.0.0.2 2>$null | Out-Null; Unregister-ScheduledTask 'probe-second' -Confirm:$false -ErrorAction SilentlyContinue
}
