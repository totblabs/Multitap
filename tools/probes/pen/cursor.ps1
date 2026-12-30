# cursor-probe: asks Windows what GetCursorInfo says of the cursor when mouse input follows a pen (a synthetic pointer device),
# with nothing of Multitap running. ASCII only (Windows PowerShell reads a file without a mark as ANSI).
# Prints one line per trial and a tally; exits 0 whatever it finds (the facts are the result).
param([string]$Set = 'a', [int]$Times = 12)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
$src = @'
using System; using System.Collections.Generic; using System.Diagnostics; using System.Drawing; using System.Runtime.InteropServices; using System.Text; using System.Threading; using System.Windows.Forms;
public static class CursorProbe {
  [StructLayout(LayoutKind.Sequential)] public struct POINT { public int x, y; }
  [StructLayout(LayoutKind.Sequential)] public struct RECT { public int left, top, right, bottom; }
  [StructLayout(LayoutKind.Sequential)] public struct POINTER_INFO {
    public uint pointerType, pointerId, frameId, pointerFlags;
    public IntPtr sourceDevice, hwndTarget;
    public POINT ptPixelLocation, ptHimetricLocation, ptPixelLocationRaw, ptHimetricLocationRaw;
    public uint dwTime, historyCount; public int InputData; public uint dwKeyStates;
    public ulong PerformanceCount; public uint ButtonChangeType;
  }
  [StructLayout(LayoutKind.Sequential)] public struct POINTER_PEN_INFO { public POINTER_INFO pointerInfo; public uint penFlags, penMask, pressure, rotation; public int tiltX, tiltY; }
  [StructLayout(LayoutKind.Sequential)] public struct POINTER_TOUCH_INFO { public POINTER_INFO pointerInfo; public uint touchFlags, touchMask; public RECT rcContact, rcContactRaw; public uint orientation, pressure; }
  [StructLayout(LayoutKind.Explicit, Size = 152)] public struct POINTER_TYPE_INFO {
    [FieldOffset(0)] public uint type;
    [FieldOffset(8)] public POINTER_TOUCH_INFO touchInfo;
    [FieldOffset(8)] public POINTER_PEN_INFO penInfo;
  }
  [StructLayout(LayoutKind.Sequential)] public struct CURSORINFO { public int cbSize, flags; public IntPtr hCursor; public POINT at; }
  [StructLayout(LayoutKind.Sequential)] public struct MOUSEINPUT { public int dx, dy; public uint mouseData, dwFlags, time; public IntPtr extra; }
  [StructLayout(LayoutKind.Sequential)] public struct INPUT { public uint type; public MOUSEINPUT mi; }
  [DllImport("user32.dll", SetLastError = true)] static extern IntPtr CreateSyntheticPointerDevice(uint pointerType, uint maxCount, uint mode);
  [DllImport("user32.dll", SetLastError = true)] static extern bool InjectSyntheticPointerInput(IntPtr device, [In] POINTER_TYPE_INFO[] info, uint count);
  [DllImport("user32.dll")] static extern void DestroySyntheticPointerDevice(IntPtr device);
  [DllImport("user32.dll", SetLastError = true)] static extern bool GetCursorInfo(ref CURSORINFO info);
  [DllImport("user32.dll", EntryPoint = "LoadCursorW")] static extern IntPtr LoadCursor(IntPtr instance, IntPtr name);
  [DllImport("user32.dll")] static extern IntPtr SetCursor(IntPtr cursor);
  [DllImport("user32.dll", SetLastError = true)] static extern IntPtr CreateCursor(IntPtr instance, int xHot, int yHot, int width, int height, byte[] and, byte[] xor);
  [DllImport("user32.dll", SetLastError = true)] static extern uint SendInput(uint count, ref INPUT input, int size);
  [DllImport("user32.dll")] static extern int GetSystemMetrics(int index);
  [DllImport("user32.dll")] static extern bool GetCursorPos(out POINT p);
  [DllImport("user32.dll")] static extern bool SetProcessDpiAwarenessContext(IntPtr value);
  [DllImport("user32.dll")] static extern bool SetForegroundWindow(IntPtr window);
  [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
  [DllImport("winmm.dll")] static extern uint timeBeginPeriod(uint ms);
  [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct STARTUPINFO { public int cb; public string lpReserved, lpDesktop, lpTitle; public int dwX, dwY, dwXSize, dwYSize, dwXCountChars, dwYCountChars, dwFillAttribute, dwFlags; public short wShowWindow, cbReserved2; public IntPtr lpReserved2, hStdInput, hStdOutput, hStdError; }
  [StructLayout(LayoutKind.Sequential)] struct PROCESS_INFORMATION { public IntPtr hProcess, hThread; public int dwProcessId, dwThreadId; }
  [DllImport("kernel32.dll", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool CreateProcessW(string app, StringBuilder command, IntPtr pa, IntPtr ta, bool inherit, uint flags, IntPtr env, string dir, ref STARTUPINFO si, out PROCESS_INFORMATION pi);
  [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);

  const uint INRANGE = 0x2, INCONTACT = 0x4, DOWN = 0x10000, UPDATE = 0x20000, UP = 0x40000;
  static readonly Stopwatch clock = Stopwatch.StartNew();
  static double Ms() { return clock.Elapsed.TotalMilliseconds; }
  static readonly object gate = new object();
  static readonly List<KeyValuePair<double, string>> seen = new List<KeyValuePair<double, string>>(), got = new List<KeyValuePair<double, string>>();
  static readonly Dictionary<IntPtr, string> names = new Dictionary<IntPtr, string>();
  static readonly Dictionary<string, List<double>> tally = new Dictionary<string, List<double>>();
  static readonly List<string> order = new List<string>();
  static volatile int hideMode = 0;
  static volatile bool sampling = true;
  static int W, H;
  static IntPtr pen = IntPtr.Zero, blankHandle = IntPtr.Zero;
  static Cursor blank;

  static string Read() {
    CURSORINFO c = new CURSORINFO(); c.cbSize = Marshal.SizeOf(typeof(CURSORINFO));
    if (!GetCursorInfo(ref c)) return "error" + Marshal.GetLastWin32Error();
    string name; if (c.hCursor == IntPtr.Zero) name = "none"; else if (!names.TryGetValue(c.hCursor, out name)) name = "other";
    return c.flags + ":" + name;
  }
  static void Sample() { string last = null; while (sampling) { string now = Read(); if (now != last) { lock (gate) seen.Add(new KeyValuePair<double, string>(Ms(), now)); last = now; } Thread.Sleep(1); } }

  public class Pad : Form {
    public Pad() { FormBorderStyle = FormBorderStyle.None; StartPosition = FormStartPosition.Manual; Bounds = Screen.PrimaryScreen.Bounds; TopMost = true; Text = "cursor probe"; BackColor = Color.DimGray; }
    protected override void WndProc(ref Message m) {
      if (m.Msg == 0x0020 || m.Msg == 0x0200) { lock (gate) got.Add(new KeyValuePair<double, string>(Ms(), m.Msg == 0x0020 ? "setcursor" : "move")); }
      if (m.Msg == 0x0020 && hideMode == 2) { SetCursor(IntPtr.Zero); m.Result = (IntPtr)1; return; }
      base.WndProc(ref m);
    }
  }
  static Pad pad; static Thread padThread;
  static void Open() {
    ManualResetEvent ready = new ManualResetEvent(false);
    padThread = new Thread(delegate() { Pad made = new Pad(); pad = made; made.Shown += delegate { made.Activate(); SetForegroundWindow(made.Handle); ready.Set(); }; Application.Run(made); });
    padThread.SetApartmentState(ApartmentState.STA); padThread.IsBackground = true; padThread.Start();
    if (!ready.WaitOne(15000)) Console.WriteLine("the window did not open");
    Thread.Sleep(300);
  }
  static void Shut() { Pad old = pad; if (old == null) return; old.Invoke(new MethodInvoker(delegate { old.Close(); })); padThread.Join(5000); pad = null; }
  // 0 shown, 1 ShowCursor(false), 2 SetCursor(null) at every WM_SETCURSOR, 3 a picture without a pixel
  static void Hide(int mode) {
    int was = hideMode; hideMode = mode;
    pad.Invoke(new MethodInvoker(delegate { if (was == 1) Cursor.Show(); if (mode == 1) Cursor.Hide(); pad.Cursor = mode == 3 ? blank : Cursors.Default; }));
  }

  static void Mouse(int dx, int dy, uint flags) {
    INPUT i = new INPUT(); i.type = 0; i.mi.dx = dx; i.mi.dy = dy; i.mi.dwFlags = flags;
    if (SendInput(1, ref i, Marshal.SizeOf(typeof(INPUT))) != 1) Console.WriteLine("SendInput error " + Marshal.GetLastWin32Error());
  }
  static void To(int x, int y) { Mouse((int)Math.Round(x * 65535.0 / (W - 1)), (int)Math.Round(y * 65535.0 / (H - 1)), 0x1 | 0x8000 | 0x4000); }
  static void By(int dx, int dy) { Mouse(dx, dy, 0x1); }

  static void PenAt(uint flags, int x, int y, uint pressure) {
    POINTER_TYPE_INFO[] a = new POINTER_TYPE_INFO[1]; a[0].type = 3;
    a[0].penInfo.pointerInfo.pointerType = 3; a[0].penInfo.pointerInfo.pointerId = 0; a[0].penInfo.pointerInfo.pointerFlags = flags;
    a[0].penInfo.pointerInfo.ptPixelLocation.x = x; a[0].penInfo.pointerInfo.ptPixelLocation.y = y;
    a[0].penInfo.penFlags = 0; a[0].penInfo.penMask = 1; a[0].penInfo.pressure = pressure;
    if (!InjectSyntheticPointerInput(pen, a, 1)) Console.WriteLine("pen frame 0x" + flags.ToString("X") + " error " + Marshal.GetLastWin32Error());
  }
  // The pen comes, touches, and ends: "out" lifts and leaves, "destroy" is given up while it touches (its device is destroyed),
  // "hover" stays over the screen.
  static void PenUse(string end, int x, int y) {
    if (pen == IntPtr.Zero) { pen = CreateSyntheticPointerDevice(3, 1, 1); if (pen == IntPtr.Zero) throw new Exception("CreateSyntheticPointerDevice error " + Marshal.GetLastWin32Error()); }
    for (int i = 0; i < 3; i++) { PenAt(INRANGE | UPDATE, x, y, 0); Thread.Sleep(20); }
    PenAt(INRANGE | INCONTACT | DOWN, x, y, 500); Thread.Sleep(150);
    if (end == "destroy") { DestroySyntheticPointerDevice(pen); pen = IntPtr.Zero; return; }
    PenAt(INRANGE | UP, x, y, 0); Thread.Sleep(30); PenAt(INRANGE | UPDATE, x, y, 0); Thread.Sleep(20);
    if (end == "out") PenAt(UPDATE, x, y, 0);
  }

  // What the cursor read as from `from` to `to`: every change with its time after `mark`, and how long it read as hidden (flags 0).
  static string Changes(double from, double to, double mark, out double hidden) {
    StringBuilder text = new StringBuilder(); hidden = 0; string state = "?"; double since = from;
    lock (gate) {
      foreach (KeyValuePair<double, string> one in seen) {
        if (one.Key <= from) { state = one.Value; continue; }
        if (one.Key > to) break;
        if (state.StartsWith("0:")) hidden += one.Key - since;
        if (text.Length == 0) text.Append(state);
        text.Append(" " + one.Value + "@" + Math.Round(one.Key - mark));
        state = one.Value; since = one.Key;
      }
    }
    if (state.StartsWith("0:")) hidden += to - since;
    if (text.Length == 0) text.Append(state);
    return text.ToString();
  }
  static string Window(double from, double to) {
    int moves = 0, sets = 0; double firstMove = -1, firstSet = -1;
    lock (gate) foreach (KeyValuePair<double, string> one in got) {
      if (one.Key < from || one.Key > to) continue;
      if (one.Value == "move") { if (moves++ == 0) firstMove = one.Key - from; } else { if (sets++ == 0) firstSet = one.Key - from; }
    }
    return "window: " + moves + " moves (first +" + Math.Round(firstMove) + "), " + sets + " setcursor (first +" + Math.Round(firstSet) + ")";
  }

  // One trial: the cursor shows under the mouse; a pen is used and ends; after `waitMs` the mouse comes back in one of four ways:
  //   abs  twelve places 120 ms apart      rel  one place, then from 40 ms on eleven movements
  //   one  one place and nothing more      none no mouse at all
  // nudge: what is done right as the pen ends ("zero": a mouse movement of nothing, "same": a place where the pointer is).
  static void Trial(string end, int waitMs, string mode, string nudge, bool newPad) {
    To(200, 200); Thread.Sleep(60); To(210, 205); Thread.Sleep(250);
    string start = Read();
    PenUse(end, 420, 330);
    if (nudge == "zero") By(0, 0); else if (nudge == "same") { POINT p; GetCursorPos(out p); To(p.x, p.y); }
    if (newPad) { Shut(); Open(); }
    Thread.Sleep(waitMs);
    string before = Read(); double mark = Ms(); int x = 200, y = 150;
    if (mode != "none") To(x, y);
    if (mode == "abs") for (int i = 1; i < 12; i++) { Thread.Sleep(120); To(x + i * 40, y + i * 25); }
    if (mode == "rel") { Thread.Sleep(40); for (int i = 1; i < 12; i++) { By(40, 25); Thread.Sleep(120); } }
    while (Ms() < mark + 3000) Thread.Sleep(20);
    double hidden; string changes = Changes(mark, mark + 3000, mark, out hidden);
    string key = end + " wait=" + waitMs + " " + mode + (nudge == "" ? "" : " nudge=" + nudge) + (newPad ? " new window" : "");
    if (!tally.ContainsKey(key)) { tally[key] = new List<double>(); order.Add(key); }
    tally[key].Add(hidden);
    if (pen != IntPtr.Zero && end == "hover") PenAt(UPDATE, 420, 330, 0);
    Console.WriteLine(key + " | start " + start + ", before " + before + " | " + changes + " | hidden " + Math.Round(hidden) + " ms | " + Window(mark, mark + 3000));
  }

  // A program is started, as a tap on an icon does. "console": a program without windows, with the feedback cursor asked for (two seconds);
  // "gui": one that makes window calls and shows none for six seconds; "plain": the console one as .NET starts it, nothing asked for.
  static void Launch(string what) {
    if (what == "plain") { ProcessStartInfo info = new ProcessStartInfo("cmd.exe", "/c ping -n 6 127.0.0.1 >nul"); info.UseShellExecute = false; info.CreateNoWindow = true; Process.Start(info); return; }
    string script = System.IO.Path.Combine(System.IO.Path.GetTempPath(), "cursor-probe-sleep.vbs");
    if (!System.IO.File.Exists(script)) System.IO.File.WriteAllText(script, "WScript.Sleep 6000");
    StringBuilder command = new StringBuilder(what == "gui" ? "wscript.exe //B //Nologo \"" + script + "\"" : "cmd.exe /c ping -n 6 127.0.0.1 >nul");
    STARTUPINFO si = new STARTUPINFO(); si.cb = Marshal.SizeOf(typeof(STARTUPINFO)); si.dwFlags = 0x40 | 0x1; si.wShowWindow = 0; PROCESS_INFORMATION pi;
    if (!CreateProcessW(null, command, IntPtr.Zero, IntPtr.Zero, false, 0x08000000, IntPtr.Zero, null, ref si, out pi)) { Console.WriteLine("CreateProcess error " + Marshal.GetLastWin32Error()); return; }
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
  }
  // The mouse after a pen while a program starts: "after" starts it between the pen and the mouse, "before" ahead of the pen,
  // "nopen" with no pen at all, "" starts none. The mouse then goes on for eight seconds.
  static void Starting(string what, string when) {
    To(200, 200); Thread.Sleep(60); To(210, 205); Thread.Sleep(250);
    string start = Read(); double began = Ms();
    if (when == "before" || when == "nopen") { Launch(what); Thread.Sleep(300); }
    if (when != "nopen") { PenUse("destroy", 420, 330); Thread.Sleep(when == "after" ? 1050 : 1200); }
    if (when == "after") { Launch(what); Thread.Sleep(150); }
    string before = Read(); double mark = Ms(); int x = 200, y = 150;
    for (int i = 0; Ms() < mark + 8000; i++) { To(x + (i % 16) * 30, y + (i % 16) * 20); Thread.Sleep(120); }
    double hidden; string changes = Changes(mark, mark + 8000, mark, out hidden);
    string key = when == "" ? "no program" : what + " " + when;
    if (!tally.ContainsKey(key)) { tally[key] = new List<double>(); order.Add(key); }
    tally[key].Add(hidden);
    Console.WriteLine(key + " | start " + start + ", before " + before + " (the program " + Math.Round(mark - began) + " ms earlier) | " + changes + " | hidden " + Math.Round(hidden) + " ms");
    Thread.Sleep(when == "" ? 0 : 1500);
  }

  // What an application's own hiding reads as, and what a pen does to that.
  static void Facts() {
    string[] how = { "shown", "ShowCursor(false)", "SetCursor(null)", "a blank picture" };
    for (int mode = 0; mode <= 3; mode++) {
      Hide(mode); To(300, 300); Thread.Sleep(100); To(320, 310); Thread.Sleep(400);
      string under = Read();
      PenUse("hover", 420, 330); Thread.Sleep(300); string hover = Read();
      PenAt(UPDATE, 420, 330, 0); Thread.Sleep(600); string left = Read();
      double mark = Ms(); To(340, 320); Thread.Sleep(120); To(360, 330); Thread.Sleep(1500);
      double hidden; string changes = Changes(mark, Ms(), mark, out hidden);
      Console.WriteLine("fact: " + how[mode] + " | under the mouse " + under + " | pen over it " + hover + " | pen gone " + left + " | the mouse again: " + changes);
    }
    Hide(0); To(300, 300); Thread.Sleep(100); To(320, 310); Thread.Sleep(400);
    Console.WriteLine("fact: shown again " + Read());
  }

  public static void Run(string set, int times) {
    SetProcessDpiAwarenessContext(new IntPtr(-4)); timeBeginPeriod(1);
    W = GetSystemMetrics(78); H = GetSystemMetrics(79);
    int[] ids = { 32512, 32513, 32514, 32515, 32516, 32631, 32642, 32643, 32644, 32645, 32646, 32648, 32649, 32650, 32651 };
    string[] called = { "arrow", "ibeam", "wait", "cross", "uparrow", "pen", "sizenwse", "sizenesw", "sizewe", "sizens", "sizeall", "no", "hand", "appstarting", "help" };
    for (int i = 0; i < ids.Length; i++) { IntPtr h = LoadCursor(IntPtr.Zero, new IntPtr(ids[i])); if (h != IntPtr.Zero && !names.ContainsKey(h)) names[h] = called[i]; }
    byte[] and = new byte[128], xor = new byte[128]; for (int i = 0; i < and.Length; i++) and[i] = 0xFF;
    blankHandle = CreateCursor(IntPtr.Zero, 0, 0, 32, 32, and, xor); blank = new Cursor(blankHandle); names[blankHandle] = "blank";
    Console.WriteLine("screen " + W + "x" + H + ", mouse present " + GetSystemMetrics(19) + ", digitizer " + GetSystemMetrics(94) + ", " + Environment.OSVersion.Version);
    Thread sampler = new Thread(Sample); sampler.IsBackground = true; sampler.Start();
    Open();
    Console.WriteLine("in front: " + (GetForegroundWindow() == pad.Handle));
    if (set == "a") {
      Facts();
      for (int n = 0; n < times; n++) {
        Trial("out", 1200, "abs", "", false); Trial("destroy", 1200, "abs", "", false); Trial("destroy", 1200, "rel", "", false);
        Trial("destroy", 1200, "one", "", false); Trial("destroy", 1200, "none", "", false);
      }
    } else if (set == "c") {
      for (int n = 0; n < times; n++) {
        Starting("", ""); Starting("console", "after"); Starting("gui", "after"); Starting("console", "before"); Starting("console", "nopen"); Starting("plain", "after");
      }
    } else {
      for (int n = 0; n < times; n++) {
        Trial("destroy", 200, "abs", "", false); Trial("destroy", 4000, "abs", "", false); Trial("destroy", 1200, "abs", "zero", false);
        Trial("destroy", 1200, "abs", "same", false); Trial("destroy", 1200, "abs", "", true); Trial("out", 1200, "rel", "", false);
      }
    }
    Console.WriteLine("tally (how long the cursor read as hidden after the mouse came back):");
    foreach (string key in order) {
      List<double> all = tally[key]; all.Sort(); int over = 0; foreach (double one in all) if (one > 30) over++;
      Console.WriteLine("  " + key + ": " + all.Count + " trials, " + over + " hidden over 30 ms, median " + Math.Round(all[all.Count / 2]) + " ms, longest " + Math.Round(all[all.Count - 1]) + " ms");
    }
    sampling = false; Shut();
  }
}
'@
Add-Type -TypeDefinition $src -ReferencedAssemblies System.Windows.Forms, System.Drawing
[CursorProbe]::Run($Set, $Times)
exit 0
