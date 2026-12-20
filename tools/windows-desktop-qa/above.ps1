# A window of Windows itself on the test desktop, as the question before a driver is installed: its process runs as
# SYSTEM, so Windows takes injected input for it only from a SYSTEM process. What reaches it goes to
# <out>\screen-events.txt as "aboveButton" and "aboveKey"; it closes when <out>\above-close exists, or after 60 s.
#   -Register   tasks that start what follows when asked: schtasks /run /tn MultitapProbeAbove (or MultitapProbeQuestion)
#   -Start      what a task runs (SYSTEM, without a desktop): starts -Window or -Question on the signed-in person's desktop
#   -Window     the window
#   -Question   no window of its own: it stores the driver whose .inf <out>\question-driver.txt names, as an installer that
#               runs as SYSTEM does, writes down the question Windows itself asks before that (whose process, and where its
#               buttons are) as "question", "questionGone" when it was answered and "questionEnd" when the driver is stored or
#               refused. While <out>\question-refuse exists it answers no itself; it ends when <out>\question-close exists, or
#               after 10 minutes.
param([Parameter(Mandatory)][string]$Out, [switch]$Register, [switch]$Start, [switch]$Window, [switch]$Question)
$ErrorActionPreference = 'Stop'
$me = "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`" -Out `"$Out`""
if ($Register) {
  foreach ($task in @{ MultitapProbeAbove = '-Window'; MultitapProbeQuestion = '-Question' }.GetEnumerator()) {
    $null = Register-ScheduledTask -TaskName $task.Key -Force -User 'S-1-5-18' -RunLevel Highest -Action (New-ScheduledTaskAction -Execute 'powershell.exe' -Argument "$me -Start $($task.Value)") -Settings (New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries)
  }
  return
}
if ($Start) {
  try {
    Add-Type @'
using System; using System.ComponentModel; using System.Runtime.InteropServices;
public static class ProbeSystem {
  [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct Startup { public int cb; public string a, Desktop, c; public int d, e, f, g, h, i, j, k; public short l, m; public IntPtr n, o, p, q; }
  [StructLayout(LayoutKind.Sequential)] struct Process { public IntPtr Handle, Thread; public int Id, ThreadId; }
  [DllImport("kernel32.dll")] static extern uint WTSGetActiveConsoleSessionId();
  [DllImport("kernel32.dll")] static extern IntPtr GetCurrentProcess();
  [DllImport("advapi32.dll", SetLastError = true)] static extern bool OpenProcessToken(IntPtr process, uint access, out IntPtr token);
  [DllImport("advapi32.dll", SetLastError = true)] static extern bool DuplicateTokenEx(IntPtr token, uint access, IntPtr security, int level, int type, out IntPtr copy);
  [DllImport("advapi32.dll", SetLastError = true)] static extern bool SetTokenInformation(IntPtr token, int what, ref uint value, int size);
  [DllImport("advapi32.dll", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool CreateProcessAsUser(IntPtr token, string image, System.Text.StringBuilder line, IntPtr a, IntPtr b, bool inherit, uint flags, IntPtr environment, string folder, ref Startup startup, out Process process);
  static void Must(bool ok) { if (!ok) throw new Win32Exception(); }
  // This process's own token with the session of the screen.
  public static int Open(string line) {
    IntPtr own, token; Must(OpenProcessToken(GetCurrentProcess(), 0x000F01FF, out own)); Must(DuplicateTokenEx(own, 0x02000000, IntPtr.Zero, 2, 1, out token));
    uint session = WTSGetActiveConsoleSessionId(); Must(SetTokenInformation(token, 12, ref session, 4));
    var startup = new Startup { Desktop = "winsta0\\default" }; startup.cb = Marshal.SizeOf(startup); Process made;
    Must(CreateProcessAsUser(token, null, new System.Text.StringBuilder(line), IntPtr.Zero, IntPtr.Zero, false, 0x08000000, IntPtr.Zero, null, ref startup, out made)); return made.Id;
  }
}
'@
    Add-Content (Join-Path $Out 'above.txt') "$((Get-Date).ToString('HH:mm:ss')) process $([ProbeSystem]::Open("powershell.exe $me $(if ($Question) { '-Question' } else { '-Window' })"))"
  } catch { Add-Content (Join-Path $Out 'above.txt') "$((Get-Date).ToString('HH:mm:ss')) not started: $_" }
  return
}
if ($Question) {
  Add-Type -AssemblyName System.Windows.Forms, System.Drawing
  Add-Type @'
using System; using System.Collections.Generic; using System.Runtime.InteropServices; using System.Text;
public class ProbeItem { public long Handle; public string Title, Class; public int Process, X, Y; }
public static class ProbeAsks {
  struct Rect { public int L, T, R, B; }
  delegate bool Each(IntPtr w, IntPtr p);
  [DllImport("user32.dll")] static extern bool EnumWindows(Each f, IntPtr p);
  [DllImport("user32.dll")] static extern bool EnumChildWindows(IntPtr w, Each f, IntPtr p);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr w);
  [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr w, out Rect r);
  [DllImport("user32.dll")] static extern int GetWindowThreadProcessId(IntPtr w, out int process);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetWindowText(IntPtr w, StringBuilder s, int n);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassName(IntPtr w, StringBuilder s, int n);
  [DllImport("user32.dll")] static extern bool PostMessage(IntPtr w, int m, IntPtr a, IntPtr b);
  [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
  static ProbeItem Item(IntPtr w) {
    var t = new StringBuilder(400); var c = new StringBuilder(200); Rect r; int p; GetWindowText(w, t, 400); GetClassName(w, c, 200); GetWindowRect(w, out r); GetWindowThreadProcessId(w, out p);
    return new ProbeItem { Handle = w.ToInt64(), Title = t.ToString(), Class = c.ToString(), Process = p, X = (r.L + r.R) / 2, Y = (r.T + r.B) / 2 };
  }
  // The windows to be seen on this desktop; with one given, what is inside it.
  public static ProbeItem[] See(long inside) {
    var all = new List<ProbeItem>(); Each f = (w, p) => { if (IsWindowVisible(w)) all.Add(Item(w)); return true; };
    if (inside == 0) EnumWindows(f, IntPtr.Zero); else EnumChildWindows(new IntPtr(inside), f, IntPtr.Zero); return all.ToArray();
  }
  public static void Press(long button) { PostMessage(new IntPtr(button), 0x00F5, IntPtr.Zero, IntPtr.Zero); }
}
'@
  [void][ProbeAsks]::SetProcessDPIAware()
  function Line($value) { [IO.File]::AppendAllText((Join-Path $Out 'screen-events.txt'), ($value | ConvertTo-Json -Compress -Depth 5) + "`n") }
  function Note([string]$text) { Add-Content (Join-Path $Out 'above.txt') "$((Get-Date).ToString('HH:mm:ss')) $text" }
  function Picture([string]$name) { $s = [Windows.Forms.SystemInformation]::VirtualScreen; $b = New-Object Drawing.Bitmap $s.Width, $s.Height; $g = [Drawing.Graphics]::FromImage($b); $g.CopyFromScreen($s.Location, [Drawing.Point]::Empty, $s.Size); $b.Save((Join-Path $Out $name)); $g.Dispose(); $b.Dispose() }
  $known = 0; $number = 0; $seen = @{}; $began = Get-Date; $late = $false; Line ([ordered]@{ event = 'questionWatch' })
  $store = Start-Process pnputil.exe -ArgumentList '/add-driver', "`"$((Get-Content (Join-Path $Out 'question-driver.txt') -Raw).Trim())`"" -WindowStyle Hidden -PassThru; $null = $store.Handle
  while ((Get-Date) -lt $began.AddMinutes(10) -and -not (Test-Path (Join-Path $Out 'question-close'))) {
    Start-Sleep -Milliseconds 200
    try {
      if ($store -and $store.HasExited) { Line ([ordered]@{ event = 'questionEnd'; exit = $store.ExitCode }); $store = $null }
      $windows = [ProbeAsks]::See(0)
      # Every window that comes is written down, so a question that looks otherwise can be told from none.
      foreach ($w in $windows) { if (-not $seen[$w.Handle]) { $seen[$w.Handle] = $true; if ($w.Title) { Note "window '$($w.Title)' $($w.Class) of $((Get-Process -Id $w.Process -ErrorAction SilentlyContinue).ProcessName)" } } }
      if (-not $late -and (Get-Date) -gt $began.AddSeconds(30)) { $late = $true; Picture 'question-after-30s.png' }
      $asks = $windows | Where-Object Title -eq 'Windows Security' | Select-Object -First 1
      if ($known -and (-not $asks -or $asks.Handle -ne $known)) { Line ([ordered]@{ event = 'questionGone'; window = $known }); $known = 0 }
      if (-not $asks) { continue }
      $inside = @([ProbeAsks]::See($asks.Handle)); $buttons = [ordered]@{}; foreach ($b in $inside | Where-Object { $_.Class -eq 'Button' -and $_.Title }) { $buttons[$b.Title.Replace('&', '')] = @($b.X, $b.Y) }
      if (-not $known) {
        if (-not $buttons.Contains('Install')) { continue }
        $process = Get-CimInstance Win32_Process -Filter "ProcessId=$($asks.Process)"; $known = $asks.Handle; $number++; Picture "question-$number.png"
        Line ([ordered]@{ event = 'question'; window = $known; process = $process.Name; user = (Invoke-CimMethod $process -MethodName GetOwner).User; buttons = $buttons })
      }
      if (Test-Path (Join-Path $Out 'question-refuse')) { $no = $inside | Where-Object { $_.Class -eq 'Button' -and $_.Title.Replace('&', '') -match '^Don.t [Ii]nstall$' } | Select-Object -First 1; if ($no) { [ProbeAsks]::Press($no.Handle) } }
    } catch { Note "question: $_" }
  }
  return
}
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
Add-Type -ReferencedAssemblies System.Windows.Forms, System.Drawing @'
using System; using System.Drawing; using System.Windows.Forms; using System.IO;
public class ProbeAbove : Form {
  readonly string file, close; readonly Timer timer = new Timer(); readonly DateTime end = DateTime.Now.AddSeconds(60);
  public ProbeAbove(string folder) {
    file = Path.Combine(folder, "screen-events.txt"); close = Path.Combine(folder, "above-close"); Text = "Multitap probe above"; FormBorderStyle = FormBorderStyle.None; TopMost = true; KeyPreview = true; ShowInTaskbar = false; BackColor = Color.Orange;
    var b = Screen.PrimaryScreen.Bounds; StartPosition = FormStartPosition.Manual; Bounds = new Rectangle(b.X + b.Width / 2, b.Y + b.Height / 8, b.Width / 4, b.Height / 4);
    KeyDown += (s, e) => Line("{\"event\":\"aboveKey\",\"code\":" + (int)e.KeyCode + ",\"down\":true}"); KeyUp += (s, e) => Line("{\"event\":\"aboveKey\",\"code\":" + (int)e.KeyCode + ",\"down\":false}");
    MouseDown += (s, e) => Line("{\"event\":\"aboveButton\",\"down\":true}"); MouseUp += (s, e) => Line("{\"event\":\"aboveButton\",\"down\":false}");
    Shown += (s, e) => Line("{\"event\":\"aboveShown\",\"system\":" + (System.Security.Principal.WindowsIdentity.GetCurrent().IsSystem ? "true" : "false") + "}"); FormClosed += (s, e) => Line("{\"event\":\"aboveClosed\"}");
    timer.Interval = 200; timer.Tick += (s, e) => { if (File.Exists(close) || DateTime.Now > end) Close(); }; timer.Start();
  }
  void Line(string value) { File.AppendAllText(file, value + "\n"); }
}
'@
[Windows.Forms.Application]::Run((New-Object ProbeAbove $Out))
