# Shared by the tests that use Windows as a person does (run.ps1 here, tools/windows-app-qa/run.ps1): looks for words on
# the screen, clicks them, and keeps one row and one picture of the screen for each step. The caller sets $Out and, for
# result.json, $windows.
$steps = New-Object System.Collections.Generic.List[object]; $began = Get-Date; $failed = $false
Add-Type -AssemblyName System.Windows.Forms, System.Drawing, UIAutomationClient, UIAutomationTypes
# Windows PowerShell puts a byte order mark on a program's standard input otherwise; the Host takes JSON only.
[Console]::InputEncoding = New-Object Text.UTF8Encoding $false
Add-Type -Namespace Probe -Name Mouse -MemberDefinition '[DllImport("user32.dll")] public static extern bool SetCursorPos(int x, int y); [DllImport("user32.dll")] public static extern void mouse_event(uint flags, int x, int y, uint data, UIntPtr extra); [DllImport("user32.dll")] public static extern bool SetProcessDPIAware(); [DllImport("user32.dll")] public static extern int GetSystemMetrics(int index);'
[void][Probe.Mouse]::SetProcessDPIAware()
# The keyboard as a real one gives it: every key with its scan code (SendKeys leaves it out).
Add-Type -Namespace Probe -Name Keys -MemberDefinition '[DllImport("user32.dll")] static extern void keybd_event(byte key, byte scan, uint flags, UIntPtr extra); [DllImport("user32.dll")] static extern uint MapVirtualKey(uint key, uint type); [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern short VkKeyScan(char letter);
  static void Key(int key, bool down) { keybd_event((byte)key, (byte)MapVirtualKey((uint)key, 0), down ? 0u : 2u, UIntPtr.Zero); System.Threading.Thread.Sleep(12); }
  public static void Hold(int key, bool down) { Key(key, down); }
  public static void Press(int key, int with) { if (with != 0) Key(with, true); Key(key, true); Key(key, false); if (with != 0) Key(with, false); }
  public static void Chord(int key, int[] with) { foreach (int held in with) Key(held, true); Key(key, true); Key(key, false); for (int i = with.Length - 1; i >= 0; i--) Key(with[i], false); }
  public static void Type(string text) { foreach (char letter in text) { short k = VkKeyScan(letter); Press(k & 255, (k & 256) != 0 ? 16 : 0); } }'

# Looks for a button by its words in the windows of these processes (ids, or a script that says which), as a screen
# reader does, and clicks it with the mouse.
function Find-Words($ids, [string]$pattern, [switch]$Button) {
  if ($ids -is [scriptblock]) { $ids = @(& $ids) }
  $root = [Windows.Automation.AutomationElement]::RootElement
  foreach ($window in $root.FindAll([Windows.Automation.TreeScope]::Children, [Windows.Automation.Condition]::TrueCondition)) {
    if ($ids -notcontains $window.Current.ProcessId) { continue }
    foreach ($element in $window.FindAll([Windows.Automation.TreeScope]::Descendants, [Windows.Automation.Condition]::TrueCondition)) {
      if (($element.Current.Name -notmatch $pattern -and $element.Current.HelpText -notmatch $pattern) -or $element.Current.BoundingRectangle.IsEmpty) { continue }
      # -Button: a button that is a window of its own, not one of the title bar.
      if (-not $Button -or ($element.Current.NativeWindowHandle -and $element.Current.ControlType -eq [Windows.Automation.ControlType]::Button)) { return $element }
    }
  }
}
Add-Type @'
using System; using System.Runtime.InteropServices;
namespace Probe { public static class Over {
  [StructLayout(LayoutKind.Sequential)] struct Point { public int X, Y; }
  [StructLayout(LayoutKind.Sequential)] struct Rect { public int Left, Top, Right, Bottom; }
  delegate bool Each(IntPtr window, IntPtr value);
  [DllImport("user32.dll")] static extern IntPtr WindowFromPoint(Point at);
  [DllImport("user32.dll")] static extern IntPtr GetAncestor(IntPtr window, uint which);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr window, out uint process);
  [DllImport("user32.dll")] static extern bool EnumWindows(Each each, IntPtr value);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr window);
  [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr window, out Rect rect);
  [DllImport("user32.dll")] static extern bool SetWindowPos(IntPtr window, IntPtr after, int x, int y, int w, int h, uint flags);
  [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
  public static string Front() { uint of; GetWindowThreadProcessId(GetForegroundWindow(), out of); try { return System.Diagnostics.Process.GetProcessById((int)of).ProcessName; } catch (Exception) { return "nothing"; } }
  // Another program's window lies over this place of the process's window: that one comes to the front. False: nothing in the way.
  public static bool Raise(int process, int x, int y) {
    uint owner; GetWindowThreadProcessId(GetAncestor(WindowFromPoint(new Point { X = x, Y = y }), 2), out owner); if (owner == process) return false;
    IntPtr mine = IntPtr.Zero;
    EnumWindows((w, _) => { uint of; Rect r; GetWindowThreadProcessId(w, out of); if (of != process || !IsWindowVisible(w) || !GetWindowRect(w, out r) || x < r.Left || x >= r.Right || y < r.Top || y >= r.Bottom) return true; mine = w; return false; }, IntPtr.Zero);
    if (mine == IntPtr.Zero) return false;
    SetWindowPos(mine, new IntPtr(-1), 0, 0, 0, 0, 0x13); SetWindowPos(mine, new IntPtr(-2), 0, 0, 0, 0, 0x13); return true;
  }
} }
'@
function Click-Words($ids, [string]$pattern, [int]$seconds, [switch]$Button) {
  $element = Wait-For "`"$pattern`" on the screen" $seconds { $e = Find-Words $ids $pattern -Button:$Button; if ($e -and $e.Current.IsEnabled) { $e } }
  $r = $element.Current.BoundingRectangle; $x = [int]($r.X + $r.Width / 2); $y = [int]($r.Y + $r.Height / 2)
  # A person brings the window to the front first when another one covers the place (this machine has a console window of its own).
  if ([Probe.Over]::Raise($element.Current.ProcessId, $x, $y)) { Start-Sleep -Milliseconds 300; Add-Content (Join-Path $Out 'raised.txt') "$((Get-Date).ToString('HH:mm:ss')) $pattern was behind another window" }
  [void][Probe.Mouse]::SetCursorPos($x, $y); Start-Sleep -Milliseconds 150
  [Probe.Mouse]::mouse_event(2, 0, 0, 0, [UIntPtr]::Zero); Start-Sleep -Milliseconds 60; [Probe.Mouse]::mouse_event(4, 0, 0, 0, [UIntPtr]::Zero); $element.Current.Name
}

function Save-Screen([string]$name) {
  try {
    # Asked of Windows each time: [Windows.Forms.Screen] keeps the size it read first, and the Host changes it.
    $b = [Drawing.Rectangle]::new(0, 0, [Probe.Mouse]::GetSystemMetrics(0), [Probe.Mouse]::GetSystemMetrics(1)); $image = New-Object Drawing.Bitmap $b.Width, $b.Height; $g = [Drawing.Graphics]::FromImage($image)
    $g.CopyFromScreen($b.Location, [Drawing.Point]::Empty, $b.Size); $image.Save((Join-Path $Out "$name.png")); $g.Dispose(); $image.Dispose()
  } catch { "screen $name not saved: $_" }
}
function Step([string]$name, [scriptblock]$run, [switch]$Optional) {
  $at = Get-Date; $row = [ordered]@{ name = $name; ok = $false; ms = 0; value = $null; error = $null }
  try { $row.value = & $run; $row.ok = $true } catch { $row.error = "$_"; if (-not $Optional) { $script:failed = $true } }
  $row.ms = [int]((Get-Date) - $at).TotalMilliseconds; $steps.Add($row)
  $text = if ($row.ok) { ($row.value | ConvertTo-Json -Compress -Depth 8) } else { $row.error }
  Write-Host ('{0,6:0.0} {1} {2} {3}' -f ((Get-Date) - $began).TotalSeconds, $(if ($row.ok) { 'PASS' } else { 'FAIL' }), $name, $(if ("$text".Length -gt 900) { "$text".Substring(0, 900) } else { $text }))
  [ordered]@{ windows = $windows; steps = $steps } | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath (Join-Path $Out 'result.json') -Encoding UTF8
  Save-Screen ('{0:00}-{1}' -f $steps.Count, $name)
  $row.ok
}
function Wait-For([string]$what, [int]$seconds, [scriptblock]$test) {
  $end = (Get-Date).AddSeconds($seconds)
  while ($true) { $value = try { & $test } catch { $null }; if ($value) { return $value }; if ((Get-Date) -gt $end) { throw "$what`: not within $seconds s" }; Start-Sleep -Milliseconds 300 }
}
