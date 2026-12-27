# The mouse as a real one gives it, and Explorer's windows and what lies in them: for the tests that drag files (drops.ps1,
# drags.ps1 and the second session of second-person.ps1). app.ps1 comes first.
Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices; using System.Threading;
public static class ProbeDrag {
  [DllImport("user32.dll")] static extern void mouse_event(uint flags, int x, int y, uint data, UIntPtr extra);
  [DllImport("user32.dll")] static extern int GetSystemMetrics(int index);
  [DllImport("kernel32.dll")] static extern IntPtr OpenProcess(uint access, bool inherit, int id);
  [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);
  [DllImport("advapi32.dll")] static extern bool OpenProcessToken(IntPtr process, uint access, out IntPtr token);
  [DllImport("advapi32.dll")] static extern bool GetTokenInformation(IntPtr token, int kind, IntPtr data, int size, out int needed);
  [DllImport("advapi32.dll")] static extern IntPtr GetSidSubAuthority(IntPtr sid, int index);
  [DllImport("user32.dll")] static extern IntPtr WindowFromPoint(Point at);
  [DllImport("user32.dll")] static extern IntPtr GetAncestor(IntPtr window, uint kind);
  [StructLayout(LayoutKind.Sequential)] struct Point { public int X, Y; }
  // The size of the screen now ([Windows.Forms.Screen] keeps the one it read first).
  public static int Width { get { return GetSystemMetrics(0); } } public static int Height { get { return GetSystemMetrics(1); } }
  // Where this session's pointer is.
  [DllImport("user32.dll")] static extern bool GetCursorPos(out Point at);
  public static int[] At() { Point at; return GetCursorPos(out at) ? new[] { at.X, at.Y } : null; }
  // The program's window that lies on top at a place.
  public static IntPtr TopAt(int x, int y) { Point at; at.X = x; at.Y = y; return GetAncestor(WindowFromPoint(at), 2); }
  // The mouse as a real one gives it: Windows sees every movement, not only the end.
  public static void Move(int x, int y) { mouse_event(0x8001, (int)((x * 65536L + 32768) / GetSystemMetrics(0)), (int)((y * 65536L + 32768) / GetSystemMetrics(1)), 0, UIntPtr.Zero); }
  static void Go(int x0, int y0, int x1, int y1, int steps) { for (int i = 1; i <= steps; i++) { Move(x0 + (x1 - x0) * i / steps, y0 + (y1 - y0) * i / steps); Thread.Sleep(12); } }
  // Takes hold of what is at the first place and stays over the second one with the button held.
  public static void Take(int x0, int y0, int x1, int y1) { Move(x0, y0); Thread.Sleep(200); mouse_event(2, 0, 0, 0, UIntPtr.Zero); Thread.Sleep(150); Go(x0, y0, x0 + 20, y0 + 6, 8); Go(x0 + 20, y0 + 6, x1, y1, 50); for (int i = 0; i < 20; i++) { Move(x1 + i % 2, y1); Thread.Sleep(25); } }
  public static void Carry(int x0, int y0, int x1, int y1) { Go(x0, y0, x1, y1, 40); for (int i = 0; i < 12; i++) { Move(x1 + i % 2, y1); Thread.Sleep(25); } }
  public static void Release() { mouse_event(4, 0, 0, 0, UIntPtr.Zero); }
  // 8192 an ordinary program, 12288 an administrator's, 16384 Windows' own.
  public static int Level(int id) { IntPtr process = OpenProcess(0x1000, false, id), token; if (process == IntPtr.Zero) return -1; IntPtr data = Marshal.AllocHGlobal(256);
    try { int size; if (!OpenProcessToken(process, 8, out token)) return -2; try { return GetTokenInformation(token, 25, data, 256, out size) ? Marshal.ReadInt32(GetSidSubAuthority(Marshal.ReadIntPtr(data), 0)) : -3; } finally { CloseHandle(token); } } finally { Marshal.FreeHGlobal(data); CloseHandle(process); } }
}
'@
# What the mouse of this session did, whoever moved it: every press and release, and now and then where it was.
Add-Type -TypeDefinition @'
using System; using System.Collections.Generic; using System.Runtime.InteropServices; using System.Text; using System.Threading;
public static class ProbeMouse {
  delegate IntPtr Hook(int code, IntPtr what, IntPtr data);
  [StructLayout(LayoutKind.Sequential)] struct Point { public int X, Y; }
  [StructLayout(LayoutKind.Sequential)] struct Event { public Point At; public uint Data, Flags, Time; public UIntPtr Extra; }
  [StructLayout(LayoutKind.Sequential)] struct Message { public IntPtr Window; public uint What; public IntPtr W, L; public uint Time; public Point At; }
  [DllImport("user32.dll", SetLastError = true)] static extern IntPtr SetWindowsHookExW(int kind, Hook call, IntPtr module, uint thread);
  [DllImport("user32.dll")] static extern IntPtr CallNextHookEx(IntPtr hook, int code, IntPtr what, IntPtr data);
  [DllImport("user32.dll")] static extern int GetMessageW(out Message message, IntPtr window, uint first, uint last);
  [DllImport("user32.dll")] static extern IntPtr WindowFromPoint(Point at);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassNameW(IntPtr window, StringBuilder name, int size);
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern IntPtr GetModuleHandleW(string name);
  static readonly List<string> lines = new List<string>(); static Hook kept; static uint last;
  static IntPtr Seen(int code, IntPtr what, IntPtr data) {
    if (code >= 0) {
      var e = (Event)Marshal.PtrToStructure(data, typeof(Event)); int kind = (int)what;
      if (kind != 0x200 || e.Time - last >= 60) {
        last = e.Time; var name = new StringBuilder(64); GetClassNameW(WindowFromPoint(e.At), name, 64);
        var word = kind == 0x200 ? "move" : kind == 0x201 ? "DOWN" : kind == 0x202 ? "UP" : "0x" + kind.ToString("x");
        lock (lines) if (lines.Count < 2000) lines.Add(DateTime.UtcNow.ToString("HH:mm:ss.fff") + " " + word + " " + e.At.X + "," + e.At.Y + " " + name + (e.Flags != 0 ? " given" : ""));
      }
    }
    return CallNextHookEx(IntPtr.Zero, code, what, data);
  }
  public static void Watch() {
    if (kept != null) return; kept = Seen;
    var thread = new Thread(() => { SetWindowsHookExW(14, kept, GetModuleHandleW(null), 0); Message message; while (GetMessageW(out message, IntPtr.Zero, 0, 0) > 0) { } }); thread.IsBackground = true; thread.Start(); Thread.Sleep(200);
  }
  public static string[] Lines() { lock (lines) { var all = lines.ToArray(); lines.Clear(); return all; } }
}
'@
# What the app's notice of a transfer says from now on, with the milliseconds since: it is a window of its own that the app draws, and its
# words are the window's name.
Add-Type -TypeDefinition @'
using System; using System.Collections.Generic; using System.Diagnostics; using System.Runtime.InteropServices; using System.Text; using System.Text.RegularExpressions; using System.Threading;
public static class ProbeNotice {
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern IntPtr FindWindowExW(IntPtr parent, IntPtr after, string kind, string name);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr window);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetWindowTextW(IntPtr window, StringBuilder text, int size);
  public static IntPtr[] Open(params string[] kinds) {
    var found = new List<IntPtr>();
    foreach (var kind in kinds) { var window = IntPtr.Zero; while ((window = FindWindowExW(IntPtr.Zero, window, kind, null)) != IntPtr.Zero) if (IsWindowVisible(window)) found.Add(window); }
    return found.ToArray();
  }
  public static string Now() {
    var now = new List<string>(); foreach (var window in Open("MultitapTransferNotice")) { var text = new StringBuilder(512); GetWindowTextW(window, text, 512); now.Add(text.ToString()); }
    return string.Join(" and ", now);
  }
  // Looked at every 20 ms on a thread of its own: it may stand for a third of a second only.
  static readonly List<string> lines = new List<string>(); static Thread watcher; static volatile bool over;
  public static void Begin() {
    lines.Clear(); over = false; var clock = Stopwatch.StartNew(); var last = "";
    watcher = new Thread(() => { while (!over) { var now = Regex.Replace(Now(), "\\s+", " "); if (now != last) { lines.Add(clock.ElapsedMilliseconds + " ms: " + (now == "" ? "(nothing)" : now)); last = now; } Thread.Sleep(20); } });
    watcher.IsBackground = true; watcher.Start();
  }
  public static string[] End() { over = true; watcher.Join(); return lines.ToArray(); }
}
'@
$shell = New-Object -ComObject Shell.Application
# What the app says about a copy during some seconds: its notice beside the window, and the card over the picture, which takes the notice's place
# while the window is in front.
function Watch-Said([int]$seconds) {
  [ProbeNotice]::Begin(); $clock = [Diagnostics.Stopwatch]::StartNew(); $last = ''; $cards = @()
  while ($clock.Elapsed.TotalSeconds -lt $seconds) {
    $card = "$(try { (Find-Words $apps 'Transferr(ed|ing)').Current.Name } catch { })" -replace '\s+', ' '
    if ($card -ne $last) { $cards += "$($clock.ElapsedMilliseconds) ms over the picture: $(if ($card) { $card } else { '(nothing)' })"; $last = $card }
    Start-Sleep -Milliseconds 100
  }
  [ProbeNotice]::End(); $cards
}
# An Explorer window of a folder at a place of the screen; the one that is open already is used again.
function Open-Folder([string]$path, [int]$x, [int]$y, [int]$w, [int]$h) {
  $of = { @($shell.Windows()) | Where-Object { try { $_.Document.Folder.Self.Path -eq $path } catch { $false } } | Select-Object -First 1 }
  if (-not (& $of)) { $null = Start-Process explorer.exe "`"$path`"" }; $window = Wait-For "the window of $path" 30 $of; $handle = [IntPtr][long]$window.HWND
  [void][ProbeView]::ShowWindow($handle, 9); [void][ProbeView]::SetWindowPos($handle, [IntPtr](-1), $x, $y, $w, $h, 0x40); $handle
}
# A window may have missed that a file came back into its folder.
function Refresh-Folder([IntPtr]$window) { foreach ($w in @($shell.Windows())) { if ([IntPtr][long]$w.HWND -eq $window) { $w.Refresh() } }; Start-Sleep 1 }
# The window that has to give or take the files must be the one on top there.
function Need-Top([IntPtr]$window, [int[]]$at) { $top = [ProbeDrag]::TopAt($at[0], $at[1]); if ($top -ne $window) { throw "another window ($top) lies over $window at $($at -join ',')" } }
function Item-Place([IntPtr]$window, [string]$name) {
  $item = Wait-For "$name in its window" 20 {
    $list = [Windows.Automation.AutomationElement]::FromHandle($window).FindAll([Windows.Automation.TreeScope]::Descendants, (New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::ControlTypeProperty), ([Windows.Automation.ControlType]::ListItem)))
    $list | Where-Object { ($_.Current.Name -eq $name -or $_.Current.Name -eq [IO.Path]::GetFileNameWithoutExtension($name)) -and -not $_.Current.BoundingRectangle.IsEmpty } | Select-Object -First 1
  }
  # In a low window the list may have moved past it. Only then it is moved: Windows shows as much of the row as fits, which in a narrow window
  # shoves the names out on the left, and the press would land in the panel beside the list.
  $list = [Windows.Automation.AutomationElement]::FromHandle($window).FindFirst([Windows.Automation.TreeScope]::Descendants, (New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::ClassNameProperty), 'UIItemsView')); $r = $item.Current.BoundingRectangle
  if ($list) {
    $l = $list.Current.BoundingRectangle
    if ($r.Top -lt $l.Top -or $r.Bottom -gt $l.Bottom - 18) { try { $item.GetCurrentPattern([Windows.Automation.ScrollItemPattern]::Pattern).ScrollIntoView(); Start-Sleep -Milliseconds 300 } catch { } }
    try { $scroll = $list.GetCurrentPattern([Windows.Automation.ScrollPattern]::Pattern); if ($scroll.Current.HorizontallyScrollable -and $scroll.Current.HorizontalScrollPercent -gt 0) { $scroll.SetScrollPercent(0, -1); Start-Sleep -Milliseconds 300 } } catch { }
    $r = $item.Current.BoundingRectangle; if ($r.X -lt $l.Left - 40) { throw "$name begins at $($r.X), left of its list ($($l.Left))" }
  }
  $at = @([int]($r.X + [Math]::Min(30, $r.Width / 2)), [int]($r.Y + [Math]::Min(20, $r.Height / 2))); Need-Top $window $at; $at
}
# The free part of a folder's window: under its last item, above the bar that scrolls sideways, at a share of its width.
function Free-Place([IntPtr]$window, [double]$share = 0.6) {
  $all = [Windows.Automation.AutomationElement]::FromHandle($window)
  $list = Wait-For 'the list of a folder' 20 { $all.FindAll([Windows.Automation.TreeScope]::Descendants, (New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::ClassNameProperty), 'UIItemsView')) | Where-Object { -not $_.Current.BoundingRectangle.IsEmpty } | Select-Object -First 1 }
  $r = $list.Current.BoundingRectangle; $under = $r.Top
  foreach ($item in $list.FindAll([Windows.Automation.TreeScope]::Descendants, (New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::ControlTypeProperty), ([Windows.Automation.ControlType]::ListItem)))) { $b = $item.Current.BoundingRectangle; if (-not $b.IsEmpty -and $b.Bottom -gt $under) { $under = $b.Bottom } }
  $left = $r.Bottom - 20 - $under; if ($left -lt 12) { throw "no free place in the folder: its list ends at $($r.Bottom), its last item at $under" }
  @([int]($r.Left + $r.Width * $share), [int]($under + $left / 2))
}
