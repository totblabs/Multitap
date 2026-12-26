# welcome.ps1 <ms>: the first moments after Windows has started, for the Host. Its service starts while the session is
# signed in and another desktop shows (the welcome screen; here one of our own), and <ms> later the person's desktop shows.
# Answers with the times (Unix ms): `running` (the service runs), `back` (the desktop shows). Only on a throwaway machine.
param([int]$Milliseconds = 1500)
$ErrorActionPreference = 'Stop'
if (-not $env:GITHUB_ACTIONS) { throw 'Only on a throwaway machine' }
Add-Type -Namespace Qa -Name Desk -MemberDefinition @'
[DllImport("user32.dll", CharSet=CharSet.Unicode, SetLastError=true)] public static extern IntPtr CreateDesktopW(string name, IntPtr device, IntPtr mode, uint flags, uint access, IntPtr security);
[DllImport("user32.dll", CharSet=CharSet.Unicode, SetLastError=true)] public static extern IntPtr OpenDesktopW(string name, uint flags, bool inherit, uint access);
[DllImport("user32.dll", SetLastError=true)] public static extern bool SwitchDesktop(IntPtr desktop);
[DllImport("user32.dll", SetLastError=true)] public static extern bool CloseDesktop(IntPtr desktop);
'@
$ms = { [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds() }
$all = [uint32]0x10000000; $own = [Qa.Desk]::OpenDesktopW('Default', 0, $false, $all); if ($own -eq [IntPtr]::Zero) { throw 'the person''s desktop' }
Stop-Service MultitapHost -Force
$other = [Qa.Desk]::CreateDesktopW('MultitapQaWelcome', [IntPtr]::Zero, [IntPtr]::Zero, 0, $all, [IntPtr]::Zero); if ($other -eq [IntPtr]::Zero) { throw 'another desktop' }
try {
  if (-not [Qa.Desk]::SwitchDesktop($other)) { throw 'the other desktop did not show' }
  Start-Service MultitapHost; $running = & $ms; $clock = [Diagnostics.Stopwatch]::StartNew()
  while ($clock.ElapsedMilliseconds -lt $Milliseconds) { Start-Sleep -Milliseconds 10 }
} finally { $shown = [Qa.Desk]::SwitchDesktop($own); $back = & $ms; $null = [Qa.Desk]::CloseDesktop($other); $null = [Qa.Desk]::CloseDesktop($own) }
if (-not $shown) { throw 'the person''s desktop did not come back' }
[Console]::Out.WriteLine((@{ running = $running; back = $back } | ConvertTo-Json -Compress))
