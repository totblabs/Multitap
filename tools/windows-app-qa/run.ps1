# The Windows app on a Windows that never had it (a machine made for this, thrown away afterwards), used as a person
# uses it: the installer, the server address, the sign-in, a desktop, its window in other sizes, a connection that is
# cut, an app that is killed, and the removal. It looks at what is really on the screen.
#   $env:MULTITAP_THROWAWAY_MACHINE = 'yes'; run.ps1 -Installer <Multitap-x.y.z.exe> -Out <folder> [-From <an earlier Multitap-x.y.z.exe>]
# The server is this repository's code with a stand-in Host that streams a test picture (tools/android-device-qa/host.mjs).
# Writes <Out>\result.json (one row for each step) and a picture of the screen after each; nothing is tried again to pass.
param([Parameter(Mandatory)][string]$Installer, [Parameter(Mandatory)][string]$Out, [string]$From = '')
$ErrorActionPreference = 'Stop'
if ($env:MULTITAP_THROWAWAY_MACHINE -ne 'yes') { throw 'Set MULTITAP_THROWAWAY_MACHINE=yes on a machine made for this.' }
$here = $PSScriptRoot; New-Item -ItemType Directory -Force $Out | Out-Null; $Out = (Resolve-Path $Out).Path; $Installer = (Resolve-Path $Installer).Path; if ($From) { $From = (Resolve-Path $From).Path }
$origin = 'http://127.0.0.1:8080'; $control = 'http://127.0.0.1:8081'
$app = Join-Path $env:ProgramFiles 'Multitap\Client\Multitap.exe'
. (Join-Path $here '..\windows-desktop-qa\steps.ps1')
Add-Type -ReferencedAssemblies System.Drawing @'
using System; using System.Collections.Generic; using System.Drawing; using System.Drawing.Imaging; using System.Runtime.InteropServices; using System.Text;
public static class ProbeView {
  [StructLayout(LayoutKind.Sequential)] public struct Rect { public int Left, Top, Right, Bottom; }
  [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] public struct Mode {
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string Name; public short Spec, Driver, Size, Extra; public int Fields, X, Y, Orientation, FixedOutput; public short Color, Duplex, YRes, TT, Collate;
    [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string Form; public short LogPixels; public int Bits, Width, Height, Flags, Frequency, A, B, C, D, E, F, G, H; }
  delegate bool Each(IntPtr window, IntPtr value);
  [DllImport("user32.dll")] static extern bool EnumWindows(Each each, IntPtr value);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr window);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr window, out uint process);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetWindowText(IntPtr window, StringBuilder text, int size);
  [StructLayout(LayoutKind.Sequential)] struct Point { public int X, Y; }
  [DllImport("user32.dll")] static extern bool GetClientRect(IntPtr window, out Rect rect);
  [DllImport("user32.dll")] static extern bool ClientToScreen(IntPtr window, ref Point point);
  [DllImport("user32.dll")] public static extern bool IsIconic(IntPtr window);
  [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr window, IntPtr after, int x, int y, int w, int h, uint flags);
  [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr window, int how);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr window, uint message, IntPtr w, IntPtr l);
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr window);
  [DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern bool EnumDisplaySettings(string device, int index, ref Mode mode);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int ChangeDisplaySettings(ref Mode mode, int flags);
  // The process's visible windows that have a title.
  public static List<KeyValuePair<IntPtr, string>> Windows(int process) {
    var found = new List<KeyValuePair<IntPtr, string>>();
    EnumWindows((w, _) => { uint owner; GetWindowThreadProcessId(w, out owner); if (owner == process && IsWindowVisible(w)) { var t = new StringBuilder(200); GetWindowText(w, t, 200); if (t.Length > 0) found.Add(new KeyValuePair<IntPtr, string>(w, t.ToString())); } return true; }, IntPtr.Zero);
    return found;
  }
  // The largest screen this machine offers up to 1920x1080: the app's windows need the room.
  public static string LargestScreen() {
    var best = new Mode(); var mode = new Mode(); mode.Size = (short)Marshal.SizeOf(typeof(Mode)); var all = new SortedSet<string>();
    for (int i = 0; EnumDisplaySettings(null, i, ref mode); i++) { all.Add(mode.Width + "x" + mode.Height); if (mode.Bits == 32 && mode.Width <= 1920 && mode.Height <= 1080 && (long)mode.Width * mode.Height > (long)best.Width * best.Height) best = mode; }
    int result = best.Width == 0 ? -99 : ChangeDisplaySettings(ref best, 0);
    return best.Width + "x" + best.Height + " result " + result + " of " + string.Join(" ", all);
  }
  // Yellow is the picture's, not the app's amber.
  static int Colour(byte[] p, int o) { int b = p[o], g = p[o + 1], r = p[o + 2];
    return r > 150 && g < 80 && b < 80 ? 0 : g > 120 && r < 80 && b < 110 ? 1 : b > 150 && r < 80 && g < 110 ? 2 : r > 170 && g > r * 0.85 && b < 90 ? 3 : -1; }
  // The test picture on the screen: red, green / blue, yellow quarters. x, y, width, height and how far (0 to 1000)
  // the white square on the middle line has walked (-1: not seen); null without the picture.
  public static int[] Picture(IntPtr window) { int left, top; using (var image = Inside(window, out left, out top)) return image == null ? null : Picture(image, left, top); }
  // The inside of the window as it is on the screen; null for a minimised one.
  static Bitmap Inside(IntPtr window, out int left, out int top) {
    Rect inside; var corner = new Point();
    if (IsIconic(window) || !GetClientRect(window, out inside) || !ClientToScreen(window, ref corner) || inside.Right < 40 || inside.Bottom < 40) { left = top = 0; return null; }
    left = corner.X; top = corner.Y; var image = new Bitmap(inside.Right, inside.Bottom, PixelFormat.Format32bppRgb);
    using (var g = Graphics.FromImage(image)) g.CopyFromScreen(left, top, 0, 0, image.Size); return image;
  }
  static byte[] Pixels(Bitmap image, out int stride) {
    var data = image.LockBits(new Rectangle(0, 0, image.Width, image.Height), ImageLockMode.ReadOnly, PixelFormat.Format32bppRgb);
    stride = data.Stride; var p = new byte[stride * image.Height]; Marshal.Copy(data.Scan0, p, 0, p.Length); image.UnlockBits(data); return p;
  }
  // The middle of the app's amber button nearest to the top of the window (the note about the toolbar has one: "OK").
  public static int[] Amber(IntPtr window) {
    int left, top, stride; using (var image = Inside(window, out left, out top)) { if (image == null) return null; var p = Pixels(image, out stride); int x0 = 1 << 30, x1 = -1, y0 = -1, y1 = -1;
      for (int y = 0; y < image.Height / 2; y += 2) { int row = 0, a = -1, b = -1; for (int x = 0; x < image.Width; x += 2) { int o = y * stride + x * 4; if (Math.Abs(p[o + 2] - 245) < 8 && Math.Abs(p[o + 1] - 166) < 8 && Math.Abs(p[o] - 35) < 12) { row++; if (a < 0) a = x; b = x; } }
        if (row >= 10) { if (y0 < 0) y0 = y; y1 = y; x0 = Math.Min(x0, a); x1 = Math.Max(x1, b); } else if (y0 >= 0 && y1 - y0 >= 12) break; else { y0 = -1; x0 = 1 << 30; x1 = -1; } }
      return y0 < 0 || y1 - y0 < 12 ? null : new[] { left + (x0 + x1) / 2, top + (y0 + y1) / 2 }; }
  }
  public static int[] Picture(Bitmap image, int left, int top) {
    int stride, w = image.Width, h = image.Height; var p = Pixels(image, out stride); var box = new int[4][]; const int step = 4;
    // A spot of one colour: an icon of the toolbar has reds and greens too, but no such spot.
    for (int y = step * 2; y < h - step * 2; y += step) for (int x = step * 2; x < w - step * 2; x += step) { int c = Colour(p, y * stride + x * 4); if (c < 0) continue;
      bool spot = true; for (int dy = -8; dy <= 8 && spot; dy += 8) for (int dx = -8; dx <= 8 && spot; dx += 8) spot = Colour(p, (y + dy) * stride + (x + dx) * 4) == c; if (!spot) continue;
      if (box[c] == null) box[c] = new[] { x, y, x, y }; var b = box[c]; b[0] = Math.Min(b[0], x); b[1] = Math.Min(b[1], y); b[2] = Math.Max(b[2], x); b[3] = Math.Max(b[3], y); }
    foreach (var b in box) if (b == null) return null;
    int[] red = box[0], green = box[1], blue = box[2], yellow = box[3];
    if (red[2] > green[0] + step || blue[2] > yellow[0] + step || red[3] > blue[1] + step || green[3] > yellow[1] + step) return null;
    // The spots end 8 to 11 pixels inside the picture.
    foreach (var b in box) { b[0] = Math.Max(0, b[0] - 8); b[1] = Math.Max(0, b[1] - 8); b[2] = Math.Min(w - 1, b[2] + 8); b[3] = Math.Min(h - 1, b[3] + 8); }
    int width = green[2] - red[0], height = blue[3] - red[1], middle = red[1] + height / 2, first = -1, last = -1; if (width < 40 || height < 40) return null;
    for (int x = red[0]; x <= green[2]; x++) { int o = middle * stride + x * 4; if (p[o] > 225 && p[o + 1] > 225 && p[o + 2] > 225) { if (first < 0) first = x; last = x; } }
    return new[] { left + red[0], top + red[1], width, height, first < 0 ? -1 : ((first + last) / 2 - red[0]) * 1000 / width };
  }
}
'@

$room = [ProbeView]::LargestScreen(); Start-Sleep 2
$os = Get-CimInstance Win32_OperatingSystem
$windows = [ordered]@{ name = $os.Caption; build = $os.Version; display = @(Get-CimInstance Win32_VideoController | ForEach-Object { "$($_.Name) $($_.CurrentHorizontalResolution)x$($_.CurrentVerticalResolution)" }); screen = $room }
$windows | ConvertTo-Json -Depth 4 | Write-Host

function State { Invoke-RestMethod "$control/state" }
function Act([string]$name) { $null = Invoke-RestMethod -Method Post "$control/do/$name" }
$apps = { App-Ids }
function App-Ids { @(Get-Process Multitap -ErrorAction SilentlyContinue | ForEach-Object Id) }
function Picture { $w = Session-Window; if (-not $w) { return }; $p = [ProbeView]::Picture($w); if ($p) { [pscustomobject]@{ x = $p[0]; y = $p[1]; width = $p[2]; height = $p[3]; square = $p[4] } } }
# A picture that is there and moves. -Still: how many seconds it may stay as it was before the interruption.
function Moving([string]$what, [int]$seconds, [scriptblock]$fits = { $true }, [int]$still = 8) {
  $at = Get-Date; $first = Wait-For "$what`: the picture" $seconds { $p = Picture; if ($p -and (& $fits $p)) { $p } }; $seen = [int]((Get-Date) - $at).TotalMilliseconds
  $next = Wait-For "$what`: the picture moves" $still { $p = Picture; if ($p -and $p.square -ge 0 -and $p.square -ne $first.square) { $p } }
  [ordered]@{ ms = $seen; movedMs = [int]((Get-Date) - $at).TotalMilliseconds; x = $next.x; y = $next.y; width = $next.width; height = $next.height }
}
function Click([int]$x, [int]$y) { [void][Probe.Mouse]::SetCursorPos($x, $y); Start-Sleep -Milliseconds 150; [Probe.Mouse]::mouse_event(2, 0, 0, 0, [UIntPtr]::Zero); Start-Sleep -Milliseconds 60; [Probe.Mouse]::mouse_event(4, 0, 0, 0, [UIntPtr]::Zero) }
# The text fields on the screen, from the top.
function Fields {
  $edit = New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::ControlTypeProperty), ([Windows.Automation.ControlType]::Edit)
  foreach ($id in App-Ids) { $of = New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::ProcessIdProperty), $id
    foreach ($window in [Windows.Automation.AutomationElement]::RootElement.FindAll([Windows.Automation.TreeScope]::Children, $of)) { $window.FindAll([Windows.Automation.TreeScope]::Descendants, $edit) | Where-Object { $_.Current.IsEnabled -and -not $_.Current.BoundingRectangle.IsEmpty } } }
}
function Type-Into([int]$nth, [string]$text) {
  $field = Wait-For "text field $($nth + 1)" 20 { $all = @(Fields | Sort-Object { $_.Current.BoundingRectangle.Y }); if ($all.Count -gt $nth) { $all[$nth] } }
  $r = $field.Current.BoundingRectangle; Click ([int]($r.X + $r.Width / 2)) ([int]($r.Y + $r.Height / 2)); Start-Sleep -Milliseconds 400
  [Probe.Keys]::Press(65, 17); Start-Sleep -Milliseconds 100; [Probe.Keys]::Type($text); Start-Sleep -Milliseconds 300
  $now = $field.Current.Name; $pattern = [Windows.Automation.ValuePattern]::Pattern; $held = $null; if ($field.TryGetCurrentPattern($pattern, [ref]$held) -and -not $field.Current.IsPassword) { $now = $held.Current.Value; if ($now -and $now -notmatch '\u2022' -and $now -ne $text) { throw "the field holds `"$now`", not `"$text`"" } }
}
function Words { foreach ($id in App-Ids) { $of = New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::ProcessIdProperty), $id
    foreach ($window in [Windows.Automation.AutomationElement]::RootElement.FindAll([Windows.Automation.TreeScope]::Children, $of)) { "[$($window.Current.Name)]"; $window.FindAll([Windows.Automation.TreeScope]::Descendants, [Windows.Automation.Condition]::TrueCondition) | Where-Object { $_.Current.Name } | ForEach-Object { "$($_.Current.Name) ($($_.Current.ControlType.ProgrammaticName -replace '^ControlType\.'))" } } } }
# The desktop's own window: the app names it after the desktop.
function Session-Window { foreach ($id in App-Ids) { foreach ($w in [ProbeView]::Windows($id)) { if ($w.Value -like 'Probe desktop*') { return $w.Key } } } }

# The setup paints its headings; its buttons say how it ended: "Close" alone after a success, "Try again" beside it otherwise.
function Run-Setup([string]$file) {
  $at = Get-Date; $setup = Start-Process $file -PassThru; $ids = { @($setup.Id) + @(Get-CimInstance Win32_Process -Filter "ParentProcessId=$($setup.Id)" | ForEach-Object { [int]$_.ProcessId }) }
  $null = Click-Words $ids '^Start install$' 60 -Button; $null = Click-Words $ids '^Install$' 10 -Button; $asked = Get-Date
  $null = Wait-For 'the end of the installation' 180 { $b = Find-Words $ids '^Close$|^Try again$' -Button; if ($b -and $b.Current.IsEnabled) { $b } }; $took = [int]((Get-Date) - $asked).TotalSeconds; Save-Screen 'setup-end'
  if (Find-Words $ids '^Try again$' -Button) { throw "the setup could not install (its log: $(Get-Content (Join-Path $env:LOCALAPPDATA 'Multitap\Logs\Installer\install-client.log') -Tail 1 -ErrorAction SilentlyContinue))" }
  $null = Click-Words $ids '^Close$' 10 -Button; if (-not $setup.WaitForExit(30000)) { throw 'the setup window stays after Close' }
  $entry = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\MultitapClient'
  [ordered]@{ exit = $setup.ExitCode; version = (Get-Item $app).VersionInfo.ProductVersion; listed = $entry.DisplayVersion; seconds = $took; temp = $env:TEMP; running = @(App-Ids).Count }
}
function Sign-In { Type-Into 0 'probe'; Type-Into 1 'Probe-desk-1280'; $null = Click-Words $apps '^Sign in$' 15 }
function Connect {
  $before = State; $null = Click-Words $apps '^Stream$' 30; $null = Wait-For 'the question' 15 { Find-Words $apps '^Connect to Probe desktop' }
  $null = Click-Words $apps '^Connect$' 10; $at = Get-Date
  $null = Wait-For 'session.start at the Host' 20 { (State).starts -gt $before.starts }; $started = [int]((Get-Date) - $at).TotalMilliseconds
  $p = Moving 'connect' 20; $s = State
  # The note about the toolbar, once for a new user. The desktop's window tells a screen reader no words: its button is found by its colour.
  $note = [ProbeView]::Amber((Session-Window)); if ($note) { Click $note[0] $note[1]; Start-Sleep 1 }
  [ordered]@{ startMs = $started; picture = $p; source = $s.source; encoded = $s.encoded; note = [bool]$note }
}
# A step that fails also says which words the app has on the screen.
function App-Step([string]$name, [scriptblock]$run, [switch]$Needed) {
  if ($script:stopped) { $steps.Add([ordered]@{ name = $name; ok = $false; skipped = $script:stopped }); return }
  $ok = @(Step $name $run)[-1]
  if (-not $ok) { try { Write-Host "       on the screen: $((Words | Select-Object -First 60) -join ' | ')" } catch { }; if ($Needed) { $script:stopped = "$name failed" } }
}

$stopped = ''; $env:MAKE_CLIP = Join-Path $env:ProgramFiles 'Git\bin\bash.exe'; $clips = Join-Path $Out 'clips'; New-Item -ItemType Directory -Force $clips | Out-Null
$broker = Start-Process node -ArgumentList "`"$(Resolve-Path (Join-Path $here '..\android-device-qa\host.mjs'))`"", "`"$clips`"", $origin, '8080', '8081', '8082' -RedirectStandardOutput (Join-Path $Out 'server.log') -RedirectStandardError (Join-Path $Out 'server-errors.log') -PassThru -WindowStyle Hidden
try {
  App-Step 'server' { (Wait-For 'the server' 30 { State }).version } -Needed
  App-Step 'install' { Run-Setup $(if ($From) { $From } else { $Installer }) } -Needed
  App-Step 'open' {
    # The setup opens the app by itself after a first installation. Closed and opened again from the desktop, as on the next day.
    $null = Wait-For 'the app opened by the setup' 20 { App-Ids }; $null = Wait-For 'its first screen' 40 { Find-Words $apps 'Server setup needed' }; Save-Screen 'first-screen'
    App-Ids | ForEach-Object { foreach ($w in [ProbeView]::Windows($_)) { [void][ProbeView]::PostMessage($w.Key, 0x10, [IntPtr]::Zero, [IntPtr]::Zero) } }; $null = Wait-For 'the app to end' 20 { -not (App-Ids) }
    $at = Get-Date; $null = Start-Process (Join-Path ([Environment]::GetFolderPath('Desktop')) 'Multitap.lnk')
    $null = Wait-For 'the first screen' 40 { Find-Words $apps 'Server setup needed' }; [int]((Get-Date) - $at).TotalMilliseconds
  } -Needed
  App-Step 'address' {
    if (-not @(Fields)) { $null = Click-Words $apps 'Server setup needed' 5 }; Type-Into 0 $origin; $null = Click-Words $apps '^Test connection$' 10; $null = Click-Words $apps '^Use HTTP for this address$' 15
    $said = Wait-For 'the answer of the server' 20 { Find-Words $apps '^Connection (OK|confirmed)' }; $words = $said.Current.Name; $null = Click-Words $apps '^Save$' 10; $words
  } -Needed
  App-Step 'signIn' { Sign-In; $at = Get-Date; $null = Wait-For 'the desktop list' 30 { Find-Words $apps 'Probe desktop' }; [int]((Get-Date) - $at).TotalMilliseconds } -Needed
  App-Step 'connect' { Connect } -Needed
  App-Step 'click' {
    $p = Wait-For 'the picture' 5 { Picture }; $before = State; Click ([int]($p.x + $p.width * 3 / 4)) ([int]($p.y + $p.height / 4))
    $null = Wait-For 'a click at the Host' 5 { (State).inputs.button -gt [int]$before.inputs.button }; (State).taps | Where-Object event -eq button | Select-Object -Last 2
  }
  App-Step 'key' { $before = State; [Probe.Keys]::Press(75, 0); $null = Wait-For 'a key at the Host' 5 { $i = (State).inputs; ([int]$i.key + [int]$i.text) -gt ([int]$before.inputs.key + [int]$before.inputs.text) }; (State).text | Select-Object -Last 2 }
  App-Step 'udp' { $at = Get-Date; $null = Wait-For 'video on UDP' 15 { $s = State; $s.path -eq 'udp' -and $s.udp.feedbacks -gt 5 }; [ordered]@{ ms = [int]((Get-Date) - $at).TotalMilliseconds; picture = Moving 'on UDP' 5; udp = (State).udp } }
  App-Step 'sizes' {
    $window = Session-Window; if (-not $window) { throw 'no window of the desktop' }; $room = [Windows.Forms.Screen]::PrimaryScreen.WorkingArea
    foreach ($part in 0.6, 0.85, 0.7) {
      $before = State; $w = [int]($room.Width * $part); $h = [int]($room.Height * $part); $at = Get-Date; [void][ProbeView]::SetWindowPos($window, [IntPtr]::Zero, $room.X + 10, $room.Y + 10, $w, $h, 0x14)
      # The desktop takes the window's new size: a new picture that fills the window from side to side.
      $null = Wait-For "a size asked for $w x $h" 10 { $s = State; $s.source -and "$($s.source)" -ne "$($before.source)" }; $asked = [int]((Get-Date) - $at).TotalMilliseconds
      $p = Moving "$w x $h" 10 { param($p) $p.width -gt $w * 0.9 -and $p.width -le $w }
      [ordered]@{ window = "$w x $h"; source = "$((State).source)"; askedMs = $asked; picture = $p }
    }
  }
  App-Step 'minimised' {
    $window = Session-Window; $before = State; [void][ProbeView]::ShowWindow($window, 6); Start-Sleep 10; if (Picture) { throw 'the picture is still on the screen' }
    $at = Get-Date; [void][ProbeView]::ShowWindow($window, 9); $p = Moving 'back' 10; if ((State).starts -ne $before.starts) { throw 'a new session instead of the same one' }; $p
  }
  # The session goes on after both: no second session.start at the Host.
  App-Step 'cut' { $before = State; Act cut; Start-Sleep -Milliseconds 300; $p = Moving 'after a cut' 15; if ((State).starts -ne $before.starts) { throw 'a new session instead of the same one' }; $p }
  App-Step 'outage' {
    $before = State; Act refuse; Act cut; Start-Sleep 6; Act accept; $at = Get-Date; $p = Moving 'after 6 s without a server' 25 { $true } 25
    $s = State; if ($s.starts -ne $before.starts) { throw 'a new session instead of the same one' }; $p.backAfterMs = [int]((Get-Date) - $at).TotalMilliseconds; $p
  }
  App-Step 'close' { $before = State; [void][ProbeView]::PostMessage((Session-Window), 0x10, [IntPtr]::Zero, [IntPtr]::Zero); Start-Sleep 1; Save-Screen 'close-question'; [Probe.Keys]::Press(13, 0); $null = Wait-For 'session.stop at the Host' 10 { (State).stops -gt $before.stops }; $null = Wait-For 'the desktop list' 10 { Find-Words $apps '^Stream$' }; 'the desktop list is back' }
  App-Step 'again' { Connect }
  if ($From) {
    # The update with a desktop open: the app closes, the new one opens by itself.
    App-Step 'update' {
      Run-Setup $Installer
    } -Needed
    App-Step 'afterUpdate' { if (-not (App-Ids)) { $null = Start-Process $app }; $null = Wait-For 'the sign-in' 40 { Find-Words $apps '^Sign in$' }; Sign-In; $null = Wait-For 'the desktop list' 30 { Find-Words $apps 'Probe desktop' }; Connect }
  }
  # Ended from outside, as Task Manager does: the next run signs in without a question about the sign-in it left, and says so once.
  App-Step 'killed' {
    App-Ids | ForEach-Object { Stop-Process -Id $_ -Force }; Start-Sleep 2; $null = Start-Process $app; $null = Wait-For 'the sign-in' 40 { Find-Words $apps '^Sign in$' }; Sign-In
    $next = Wait-For 'the desktop list' 30 { Find-Words $apps 'Probe desktop|^Sign out and sign in$' }; if ($next.Current.Name -match '^Sign out') { throw 'asked about the sign-in of its own earlier run' }
    (Wait-For 'the record of the earlier end' 60 { Invoke-RestMethod "$control/events" | ForEach-Object { $_ } | Where-Object { $_.event -eq 'appStarted' -and "$($_.code)$($_ | ConvertTo-Json -Compress -Depth 6)" -match 'app_ended' } | Select-Object -First 1 })
  }
  App-Step 'afterKill' { Connect }
  # What "Uninstall" in Windows settings runs.
  App-Step 'remove' {
    $entry = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\MultitapClient'; if ($entry.UninstallString -notmatch '^"([^"]+)"\s*(.*)$') { throw $entry.UninstallString }
    $at = Get-Date; $p = Start-Process $Matches[1] -ArgumentList $Matches[2] -PassThru
    $ids = { @(Get-CimInstance Win32_Process | Where-Object { $_.CommandLine -match '--uninstall' } | ForEach-Object { [int]$_.ProcessId }) + $p.Id }
    $null = Click-Words $ids '^Remove$' 30 -Button; $null = Wait-For 'the end of the removal' 90 { $b = Find-Words $ids '^Close$' -Button; if ($b -and $b.Current.IsEnabled) { $b } }; Save-Screen 'removed'; $null = Click-Words $ids '^Close$' 10 -Button; Start-Sleep 3
    $left = [ordered]@{}; $files = @(Get-ChildItem (Join-Path $env:ProgramFiles 'Multitap') -Recurse -File -ErrorAction SilentlyContinue); if ($files) { $left.files = @($files | Select-Object -First 5 -ExpandProperty FullName) }
    if (App-Ids) { $left.running = @(App-Ids).Count }; if (Test-Path 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\MultitapClient') { $left.entry = $true }
    $links = @([Environment]::GetFolderPath('Desktop'), [Environment]::GetFolderPath('CommonDesktopDirectory'), [Environment]::GetFolderPath('CommonPrograms'), [Environment]::GetFolderPath('Programs') | ForEach-Object { Get-ChildItem $_ -Recurse -Filter 'Multitap*.lnk' -ErrorAction SilentlyContinue }); if ($links) { $left.links = @($links.FullName) }
    if ($left.Count) { throw ($left | ConvertTo-Json -Compress) }; [ordered]@{ seconds = [int]((Get-Date) - $at).TotalSeconds }
  }
} finally {
  try { State | ConvertTo-Json -Depth 8 | Set-Content (Join-Path $Out 'state-end.json') -Encoding UTF8; (Invoke-WebRequest "$control/events" -UseBasicParsing).Content | Set-Content (Join-Path $Out 'events.json') -Encoding UTF8 } catch { }
  [ordered]@{ windows = $windows; steps = $steps } | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath (Join-Path $Out 'result.json') -Encoding UTF8
  if (-not $broker.HasExited) { Stop-Process -Id $broker.Id -Force }; Remove-Item -Recurse -Force $clips -ErrorAction SilentlyContinue
  $logs = Join-Path $env:LOCALAPPDATA 'Multitap\Logs'; if (Test-Path $logs) { Copy-Item -Recurse $logs (Join-Path $Out 'logs') }
  Get-WinEvent -FilterHashtable @{ LogName = 'System', 'Application'; Level = 1, 2; StartTime = $began } -ErrorAction SilentlyContinue | Select-Object TimeCreated, ProviderName, Id, Message | ConvertTo-Json -Depth 3 | Set-Content (Join-Path $Out 'windows-errors.json') -Encoding UTF8
}
exit [int]([bool]($failed -or $stopped))
