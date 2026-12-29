# The Windows app used as a person uses it, for the tests that do (run.ps1 here, tools/windows-desktop-qa/run.ps1 -App):
# its setup, its windows and fields, the first use. steps.ps1 comes first; the caller sets $origin.
$app = Join-Path $env:ProgramFiles 'Multitap\Client\Multitap.exe'; $stopped = ''
# A company's PC: the person has an ordinary account, and someone else's administrator account approves the installation.
# $ordinary is then who uses the app and $approver who runs its setup and its removal; without them this account does both.
$ordinary = $null; $approver = $null
function New-Account([string]$name, [string]$group) {
  $secret = ConvertTo-SecureString ('Pq-' + [guid]::NewGuid().ToString('N').Substring(0, 12) + '-7') -AsPlainText -Force
  $null = New-LocalUser -Name $name -Password $secret -PasswordNeverExpires; Add-LocalGroupMember -SID $group -Member $name; New-Object Management.Automation.PSCredential "$env:COMPUTERNAME\$name", $secret
}
# A program that asks for an administrator cannot be started with a name and a password: Windows gives such a start the
# account's ordinary half. The token of a batch logon is the whole one, as after someone typed the password in the question.
Add-Type @'
using System; using System.ComponentModel; using System.Runtime.InteropServices; using System.Text;
public static class ProbeLogon {
  [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct Startup { public int Size; public string Reserved, Desktop, Title; public int X, Y, Width, Height, Columns, Rows, Fill, Flags; public short Show, More; public IntPtr Bytes, In, Out, Error; }
  [StructLayout(LayoutKind.Sequential)] struct Started { public IntPtr Process, Thread; public int Id, ThreadId; }
  [DllImport("advapi32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern bool LogonUserW(string user, string domain, string password, int type, int provider, out IntPtr token);
  [DllImport("advapi32.dll", CharSet = CharSet.Unicode, SetLastError = true)] static extern bool CreateProcessWithTokenW(IntPtr token, int logon, string file, StringBuilder command, int flags, IntPtr environment, string folder, ref Startup startup, out Started started);
  [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);
  public static int Start(string user, string password, string command) {
    IntPtr token; if (!LogonUserW(user, ".", password, 4, 0, out token)) throw new Win32Exception();
    var startup = new Startup(); startup.Size = Marshal.SizeOf(typeof(Startup)); Started started;
    try { if (!CreateProcessWithTokenW(token, 1, null, new StringBuilder(command, 32000), 0, IntPtr.Zero, "C:\\", ref startup, out started)) throw new Win32Exception(); } finally { CloseHandle(token); }
    CloseHandle(started.Thread); CloseHandle(started.Process); return started.Id;
  }
}
'@
# The setup and the removal: by $approver when there is one.
function Start-Approved([string]$file, [string]$arguments) {
  if ($approver) { $started = [Diagnostics.Process]::GetProcessById([ProbeLogon]::Start($approver.GetNetworkCredential().UserName, $approver.GetNetworkCredential().Password, "`"$file`" $arguments")); $null = $started.Handle; return $started }
  $how = @{ FilePath = $file; PassThru = $true }; if ($arguments) { $how.ArgumentList = $arguments }; Start-Process @how
}
function Start-App { if ($ordinary) { $null = Start-Process $app -Credential $ordinary -LoadUserProfile -WorkingDirectory 'C:\' } else { $null = Start-Process $app } }
# Where the app of the person who uses it keeps its files.
function App-Data { if (-not $ordinary) { return Join-Path $env:LOCALAPPDATA 'Multitap' }
  $sid = (New-Object Security.Principal.NTAccount $ordinary.UserName).Translate([Security.Principal.SecurityIdentifier]).Value
  Join-Path (Get-ItemProperty "HKLM:\SOFTWARE\Microsoft\Windows NT\CurrentVersion\ProfileList\$sid").ProfileImagePath 'AppData\Local\Multitap' }
function Link-Target([string]$path) { if (Test-Path -LiteralPath $path) { (New-Object -ComObject WScript.Shell).CreateShortcut($path).TargetPath } }
Add-Type -ReferencedAssemblies System.Drawing, System.Windows.Forms @'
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
  // The window covers its whole screen.
  [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr window, out Rect rect);
  public static string Frame(IntPtr window) { Rect r; return GetWindowRect(window, out r) ? r.Left + "," + r.Top + " " + (r.Right - r.Left) + "x" + (r.Bottom - r.Top) : ""; }
  public static bool FullScreen(IntPtr window) { Rect r; if (!GetWindowRect(window, out r)) return false; var b = System.Windows.Forms.Screen.FromHandle(window).Bounds; return r.Left <= b.Left && r.Top <= b.Top && r.Right >= b.Right && r.Bottom >= b.Bottom; }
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
  // The small picture a Host gives of its screen (thumbnail-capture-v1), which the stand-in Host makes with the clip's quarters the
  // other way round: yellow, blue / green, red. Where it is in a part of the screen (x, y, width, height); null without it.
  public static int[] Small(int left, int top, int width, int height) {
    if (width < 40 || height < 40) return null;
    using (var image = new Bitmap(width, height, PixelFormat.Format32bppRgb)) {
      using (var g = Graphics.FromImage(image)) g.CopyFromScreen(left, top, 0, 0, image.Size);
      int stride; var p = Pixels(image, out stride); var box = new int[4][]; const int step = 2;
      for (int y = 4; y < height - 4; y += step) for (int x = 4; x < width - 4; x += step) { int c = Colour(p, y * stride + x * 4); if (c < 0) continue;
        bool spot = true; for (int dy = -4; dy <= 4 && spot; dy += 4) for (int dx = -4; dx <= 4 && spot; dx += 4) spot = Colour(p, (y + dy) * stride + (x + dx) * 4) == c; if (!spot) continue;
        if (box[c] == null) box[c] = new[] { x, y, x, y }; var b = box[c]; b[0] = Math.Min(b[0], x); b[1] = Math.Min(b[1], y); b[2] = Math.Max(b[2], x); b[3] = Math.Max(b[3], y); }
      foreach (var b in box) if (b == null) return null;
      int[] red = box[0], green = box[1], blue = box[2], yellow = box[3];
      if (yellow[2] > blue[0] + 8 || green[2] > red[0] + 8 || yellow[3] > green[1] + 8 || blue[3] > red[1] + 8) return null;
      int w = red[2] - yellow[0], h = red[3] - yellow[1]; return w < 40 || h < 20 ? null : new[] { left + yellow[0], top + yellow[1], w, h };
    }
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

$apps = { App-Ids }
function App-Ids { @(Get-Process Multitap -ErrorAction SilentlyContinue | ForEach-Object Id) }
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
# From app 1.1.92 on the setup ends by itself once the app it started shows a window (within 60 s): nobody presses Close then (closedItself).
# -Arguments: the switch the app gives a setup it starts. -Look: pictures of its first page and of its question, under this name.
function Run-Setup([string]$file, [string]$arguments = '', [string]$look = '') {
  $at = Get-Date; $setup = Start-Approved $file $arguments; $ids = { @($setup.Id) + @(Get-CimInstance Win32_Process -Filter "ParentProcessId=$($setup.Id)" | ForEach-Object { [int]$_.ProcessId }) }
  if ($look) { $null = Wait-For 'its first page' 60 { Find-Words $ids '^Start install$' -Button }; Start-Sleep 1; Save-Screen "$look-welcome" }
  $null = Click-Words $ids '^Start install$' 60 -Button
  if ($look) { $null = Wait-For 'its question' 10 { Find-Words $ids '^Install$' -Button }; Start-Sleep 1; Save-Screen "$look-question" }
  $null = Click-Words $ids '^Install$' 10 -Button; $asked = Get-Date
  $ended = Wait-For 'the end of the installation' 180 { if ($setup.HasExited) { 'gone' } else { $b = Find-Words $ids '^Close$|^Try again$' -Button; if ($b -and $b.Current.IsEnabled) { $b } } }; $took = [int]((Get-Date) - $asked).TotalSeconds; Save-Screen 'setup-end'
  $itself = $ended -is [string]
  # A setup that is gone without having finished (it crashed, or was ended) is not one that closed itself.
  if ($itself -and $setup.ExitCode -ne 0) { throw "the setup ended with exit $($setup.ExitCode) (its log: $(Get-Content (Join-Path $env:LOCALAPPDATA 'Multitap\Logs\Installer\install-client.log') -Tail 1 -ErrorAction SilentlyContinue))" }
  if (-not $itself -and (Find-Words $ids '^Try again$' -Button)) { throw "the setup could not install (its log: $(Get-Content (Join-Path $env:LOCALAPPDATA 'Multitap\Logs\Installer\install-client.log') -Tail 1 -ErrorAction SilentlyContinue))" }
  $version = (Get-Item $app).VersionInfo.ProductVersion
  if (-not $itself) {
    if ([version]($version -replace '\+.*') -ge [version]'1.1.92') {
      # A setup that leaves its window behind the app it opened is the fault this looks for.
      if (-not $setup.WaitForExit(70000)) { Save-Screen 'setup-stayed'; throw 'the setup window stayed after it opened the app' }
      if ($setup.ExitCode -ne 0) { throw "the setup ended with exit $($setup.ExitCode)" }
      $itself = $true
    } else {
      $null = Click-Words $ids '^Close$' 10 -Button; if (-not $setup.WaitForExit(30000)) { throw 'the setup window stays after Close' }
    }
  }
  $entry = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\MultitapClient'
  [ordered]@{ exit = $setup.ExitCode; version = $version; listed = $entry.DisplayVersion; seconds = $took; closedItself = $itself; temp = $env:TEMP; running = @(App-Ids).Count }
}
# A copy of the setup where the app puts the ones it starts (product_update.hpp): in a folder that only administrators may write. From
# there a setup knows that the installed app started it.
function Stage-Setup([string]$file) {
  $root = Join-Path $env:ProgramData 'Multitap-Updates'; $stage = Join-Path $root "{$([guid]::NewGuid().ToString().ToUpperInvariant())}"
  foreach ($folder in $root, $stage) { if (-not (Test-Path -LiteralPath $folder)) { $null = New-Item -ItemType Directory $folder }
    $acl = New-Object Security.AccessControl.DirectorySecurity; $acl.SetSecurityDescriptorSddlForm('O:BAG:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)'); Set-Acl -LiteralPath $folder -AclObject $acl }
  Copy-Item -LiteralPath $file $stage; Join-Path $stage (Split-Path -Leaf $file)
}
# Right after an installation this machine is busy for a while, and the server runs on it too: checking a password, which
# takes two seconds here, took thirteen, and more than the fifteen the app waits. So first wait until it is calm.
function Wait-Calm {
  $at = Get-Date; $calm = 0
  while ($calm -lt 3 -and ((Get-Date) - $at).TotalSeconds -lt 120) { if ((Get-CimInstance Win32_PerfFormattedData_PerfOS_Processor -Filter "Name='_Total'").PercentProcessorTime -lt 40) { $calm++ } else { $calm = 0 }; Start-Sleep 1 }
  [int]((Get-Date) - $at).TotalSeconds
}
# The machine's own console can lie over an app that the setup opened: clicks and keys would go there.
# So can Windows' own note about this machine's paging file.
function Clear-View {
  # A console window belongs to its program, not to conhost, when Windows is asked: every one of them by its class.
  [Windows.Automation.AutomationElement]::RootElement.FindAll([Windows.Automation.TreeScope]::Children, (New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::ClassNameProperty), 'ConsoleWindowClass')) | ForEach-Object { [void][ProbeView]::ShowWindow([IntPtr]$_.Current.NativeWindowHandle, 6) }
  Get-Process SystemProperties* -ErrorAction SilentlyContinue | Stop-Process -Force; Get-Process WindowsTerminal, conhost, OpenConsole -ErrorAction SilentlyContinue | ForEach-Object { foreach ($w in [ProbeView]::Windows($_.Id)) { [void][ProbeView]::ShowWindow($w.Key, 6) } }; Start-Sleep -Milliseconds 500
}
Add-Type -Name ProbeFront -Namespace '' -MemberDefinition '[DllImport("user32.dll")] public static extern IntPtr GetForegroundWindow(); [DllImport("user32.dll")] public static extern uint GetWindowThreadProcessId(IntPtr window, out int id);' -ErrorAction SilentlyContinue
function Front { $w = [ProbeFront]::GetForegroundWindow(); $id = 0; [void][ProbeFront]::GetWindowThreadProcessId($w, [ref]$id); "$((Get-Process -Id $id -ErrorAction SilentlyContinue).ProcessName) ($id)" }
function Sign-In {
  Clear-View; $front = @(Front); Type-Into 0 'probe'; $front += Front; Type-Into 1 'Probe-desk-1280'; $front += Front; Save-Screen 'typed'
  $null = Click-Words $apps '^Sign in$' 15; Start-Sleep 1
  # What was typed did not reach the app: say which program had the keyboard, and keep the picture of it.
  if (Find-Words $apps '^Enter your ID and password') { Copy-Item (Join-Path $Out 'typed.png') (Join-Path $Out 'typed-lost.png') -Force; throw "the app did not get what was typed; in front before, after the ID, after the password: $($front -join ', ')" }
}
# A step that fails also says which words the app has on the screen, and keeps what it reported to the server and (where it runs in
# a second session, tools/windows-desktop-qa/second-person.ps1) the picture of that session.
function Keep-Said([string]$name) {
  if ($control) { try { Invoke-RestMethod "$control/events" | ForEach-Object { $_ } | ForEach-Object { $_ | ConvertTo-Json -Compress -Depth 6 } | Set-Content (Join-Path $Out "app-$name.txt") -Encoding UTF8 } catch { Write-Host "       nothing kept of the app: $_" } }
  if ($second -and $second.id) { try {
    $said = In-Second { param($file) $b = New-Object Drawing.Bitmap ([Windows.Forms.SystemInformation]::VirtualScreen.Width), ([Windows.Forms.SystemInformation]::VirtualScreen.Height); $g = [Drawing.Graphics]::FromImage($b); $g.CopyFromScreen(0, 0, 0, 0, $b.Size); $b.Save($file); $g.Dispose(); $b.Dispose(); (Words | Select-Object -First 60) -join ' | ' } @((Join-Path $second.box "$name.png"))
    Write-Host "       on the screen of the second session: $said" } catch { Write-Host "       nothing kept of the second session: $_" } }
}
function App-Step([string]$name, [scriptblock]$run, [switch]$Needed) {
  if ($script:stopped) { $steps.Add([ordered]@{ name = $name; ok = $false; skipped = $script:stopped }); return }
  $ok = @(Step $name $run)[-1]
  if (-not $ok) { try { Write-Host "       on the screen: $((Words | Select-Object -First 60) -join ' | ')" } catch { }; Keep-Said $name; if ($Needed) { $script:stopped = "$name failed" } }
}

# The icon is on the desktop the person sees: this account's own, or everyone's when another account approved. Setups before
# 1.1.78 put it on the approver's desktop, and nothing in the Start menu.
function Test-Icons {
  $new = [version]((Get-Item $app).VersionInfo.ProductVersion -replace '\+.*') -ge [version]'1.1.78'
  $icon = Join-Path ([Environment]::GetFolderPath($(if ($ordinary) { 'CommonDesktopDirectory' } else { 'Desktop' }))) 'Multitap.lnk'; if (($new -or -not $ordinary) -and (Link-Target $icon) -ne $app) { throw "$icon opens $(Link-Target $icon)" }
  $menu = Join-Path ([Environment]::GetFolderPath('CommonPrograms')) 'Multitap.lnk'; if ($new -and (Link-Target $menu) -ne $app) { throw "$menu opens $(Link-Target $menu)" }; $icon
}
# The server's address, on the app's first screen.
function Give-Address {
  if (-not @(Fields)) { $null = Click-Words $apps 'Server setup needed' 5 }; Type-Into 0 $origin; $null = Click-Words $apps '^Test connection$' 10; $null = Click-Words $apps '^Use HTTP for this address$' 15
  $said = Wait-For 'the answer of the server' 20 { Find-Words $apps '^Connection (OK|confirmed)' }; $words = $said.Current.Name; $null = Click-Words $apps '^Save$' 10; $words
}
# The first start, the server's address and the sign-in.
function First-Use {
  App-Step 'open' {
    # The setup opens the app by itself after a first installation. Closed and opened again from the desktop, as on the next day.
    $null = Wait-For 'the app opened by the setup' 20 { App-Ids }; $null = Wait-For 'its first screen' 40 { Find-Words $apps 'Server setup needed' }; Save-Screen 'first-screen'
    App-Ids | ForEach-Object { foreach ($w in [ProbeView]::Windows($_)) { [void][ProbeView]::PostMessage($w.Key, 0x10, [IntPtr]::Zero, [IntPtr]::Zero) } }; $null = Wait-For 'the app to end' 20 { -not (App-Ids) }
    $icon = Test-Icons
    $at = Get-Date; if ($ordinary) { Start-App } else { $null = Start-Process $icon }
    $null = Wait-For 'the first screen' 40 { Find-Words $apps 'Server setup needed' }; $took = [int]((Get-Date) - $at).TotalMilliseconds
    [ordered]@{ ms = $took; account = (Get-Process Multitap -IncludeUserName | Select-Object -First 1).UserName; files = App-Data }
  } -Needed
  App-Step 'address' { Give-Address } -Needed
  App-Step 'signIn' { Sign-In; $at = Get-Date; $null = Wait-For 'the desktop list' 30 { Find-Words $apps 'Probe desktop' }; [int]((Get-Date) - $at).TotalMilliseconds } -Needed
  App-Step 'autoSignOut' {
    if ([version]((Get-Item $app).VersionInfo.ProductVersion -replace '\+.*') -lt [version]'1.1.99') { return 'from 1.1.99' }
    # On the first screen, by name with its switch. (In a narrow window of 1.1.99 the time left opened the switch.)
    $switch = { foreach ($id in App-Ids) { $of = New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::ProcessIdProperty), $id
        foreach ($w in [Windows.Automation.AutomationElement]::RootElement.FindAll([Windows.Automation.TreeScope]::Children, $of)) { $w.FindAll([Windows.Automation.TreeScope]::Descendants, (New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::NameProperty), 'Auto sign-out')) | Where-Object { $p = $null; $_.TryGetCurrentPattern([Windows.Automation.TogglePattern]::Pattern, [ref]$p) } | Select-Object -First 1 } } }
    $null = Wait-For 'the time left' 10 { Find-Words $apps '^Auto sign-out in \d+(:\d\d| min)' }; $narrow = -not (& $switch); if ($narrow -and [version]((Get-Item $app).VersionInfo.ProductVersion -replace '\+.*') -ge [version]'1.1.100') { throw 'its switch is not on the list itself' }; if ($narrow) { $null = Click-Words $apps '^Auto sign-out in \d+(:\d\d| min)' 5 }
    $r = (Wait-For 'the switch' 5 $switch).Current.BoundingRectangle; $x = [int]($r.X + $r.Width / 2); $y = [int]($r.Y + $r.Height / 2); $at = Get-Date
    Click $x $y; $null = Wait-For 'auto sign-out off' 10 { Find-Words $apps '^Auto sign-out off' }; $ms = [int]((Get-Date) - $at).TotalMilliseconds; Save-Screen 'auto-sign-out-off'
    Click $x $y; $null = Wait-For 'auto sign-out on again' 10 { Find-Words $apps '^Auto sign-out in \d+(:\d\d| min)' }; if ($narrow) { [Probe.Keys]::Press(27, 0); Start-Sleep -Milliseconds 500 }
    [ordered]@{ narrow = $narrow; offMs = $ms; switch = "$($r.Width)x$($r.Height)" }
  }
}
