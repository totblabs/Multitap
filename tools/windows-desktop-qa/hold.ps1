# The program at the desktop for the test of the mouse lock (hold.mjs): a window over the whole screen that writes down where the pointer
# is, when, and which mouse a click came from, and that treats the pointer as games do. Asked over 127.0.0.1:<Port>, one line, one answer.
#   mode places|hide|centre|spot|room|own <speed>|drop|keep, moving on|off, at, front, take, quit
param([Parameter(Mandatory)][int]$Port)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
Add-Type @'
using System; using System.Collections.Generic; using System.Diagnostics; using System.Drawing; using System.IO; using System.Net; using System.Net.Sockets; using System.Runtime.InteropServices; using System.Text; using System.Threading; using System.Windows.Forms;
public class ProbeHold : Form {
  [StructLayout(LayoutKind.Sequential)] struct Spot { public int X, Y; }
  [StructLayout(LayoutKind.Sequential)] struct Box { public int Left, Top, Right, Bottom; }
  [StructLayout(LayoutKind.Sequential)] struct Place { public IntPtr Window, After; public int X, Y, Width, Height; public uint Flags; }
  [StructLayout(LayoutKind.Sequential)] struct RawKind { public ushort Page, Usage; public uint Flags; public IntPtr Window; }
  [StructLayout(LayoutKind.Sequential)] struct RawMouse { public uint Type, Size; public IntPtr Device, Way; public ushort Flags, Pad, Buttons, Data; public uint Raw; public int X, Y; public uint Extra; }
  [DllImport("user32.dll")] static extern bool SetProcessDpiAwarenessContext(IntPtr value);
  [DllImport("user32.dll")] static extern int GetSystemMetrics(int index);
  [DllImport("user32.dll")] static extern bool GetCursorPos(out Spot at);
  [DllImport("user32.dll")] static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] static extern IntPtr WindowFromPoint(Spot at);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr window);
  [DllImport("user32.dll")] static extern int GetWindowLong(IntPtr window, int index);
  [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr window, out Box box);
  [DllImport("user32.dll")] static extern bool ShowWindow(IntPtr window, int how);
  [DllImport("user32.dll", SetLastError = true)] static extern bool SetWindowPos(IntPtr window, IntPtr after, int x, int y, int w, int h, uint flags);
  [DllImport("user32.dll")] static extern IntPtr GetTopWindow(IntPtr parent);
  [DllImport("user32.dll")] static extern IntPtr GetWindow(IntPtr window, uint which);
  [DllImport("user32.dll")] static extern IntPtr GetAncestor(IntPtr window, uint which);
  [DllImport("user32.dll")] static extern bool ShowWindowAsync(IntPtr window, int how);
  [DllImport("user32.dll")] static extern bool InSendMessage();
  [DllImport("user32.dll")] static extern bool SetForegroundWindow(IntPtr window);
  [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr window, out uint process);
  [DllImport("user32.dll")] static extern void mouse_event(uint flags, int x, int y, uint data, UIntPtr extra);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetWindowText(IntPtr window, StringBuilder text, int most);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassName(IntPtr window, StringBuilder text, int most);
  [DllImport("user32.dll")] static extern bool ClipCursor(ref Box box);
  [DllImport("user32.dll")] static extern bool ClipCursor(IntPtr none);
  [DllImport("user32.dll")] static extern bool RegisterRawInputDevices(RawKind[] kinds, uint count, uint size);
  [DllImport("user32.dll")] static extern uint GetRawInputData(IntPtr input, uint what, out RawMouse data, ref uint size, uint header);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern uint GetRawInputDeviceInfo(IntPtr device, uint what, StringBuilder name, ref uint size);
  [DllImport("winmm.dll")] static extern uint timeBeginPeriod(uint ms);
  [StructLayout(LayoutKind.Sequential)] struct Low { public Spot At; public uint Data, Flags, Time; public UIntPtr Extra; }
  delegate IntPtr LowMouse(int code, IntPtr what, ref Low low);
  [DllImport("user32.dll", SetLastError = true)] static extern IntPtr SetWindowsHookEx(int kind, LowMouse proc, IntPtr module, uint thread);
  [DllImport("user32.dll")] static extern bool UnhookWindowsHookEx(IntPtr hook);
  [DllImport("user32.dll")] static extern IntPtr CallNextHookEx(IntPtr hook, int code, IntPtr what, ref Low low);
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern IntPtr GetModuleHandle(string name);
  public static void Aware() { SetProcessDpiAwarenessContext(new IntPtr(-4)); timeBeginPeriod(1); }
  sealed class Mouse { public long Reports, X, Y, Wheel, Down, Up; }
  readonly object gate = new object(); readonly List<long[]> trace = new List<long[]>(); readonly List<string> events = new List<string>(), moves = new List<string>(); readonly Dictionary<IntPtr, string> names = new Dictionary<IntPtr, string>(); readonly Dictionary<string, Mouse> mice = new Dictionary<string, Mouse>();
  readonly System.Windows.Forms.Timer timer = new System.Windows.Forms.Timer(); readonly int port; int step; bool moving, hidden; string mode = "places"; volatile bool ended; IntPtr own; readonly List<string> order = new List<string>(); readonly long born = Stopwatch.GetTimestamp();
  long pause, paused;  // the longest that one look at the pointer took: then Windows itself stood still, for every program
  double ownX, ownY, speed;  // the program's own pointer: where it is, and its pixels for a count of the mouse
  LowMouse drop; IntPtr hook; long dropped;  // drops what a program injects of the mouse, or keeps every movement from the pointer
  long starve, starved;  // the longest a thread of ordinary priority that sleeps a millisecond at a time was away: then the processor was taken
  public ProbeHold(int port) {
    this.port = port; Text = "Multitap probe hold"; FormBorderStyle = FormBorderStyle.None; TopMost = true; StartPosition = FormStartPosition.Manual; DoubleBuffered = true; ResizeRedraw = true; BackColor = Color.FromArgb(24, 32, 48);
    timer.Interval = 15; timer.Tick += (s, e) => { step++; if (step % 10 == 1) Fit(); if (moving) Invalidate(new Rectangle(0, 40, Width, 48)); }; timer.Start(); Fit();
  }
  void Fit() { var all = new Rectangle(0, 0, GetSystemMetrics(0), GetSystemMetrics(1)); if (Bounds != all) Bounds = all; }
  protected override void OnHandleCreated(EventArgs e) {
    base.OnHandleCreated(e); own = Handle; RegisterRawInputDevices(new[] { new RawKind { Page = 1, Usage = 2, Flags = 0x100, Window = Handle } }, 1, (uint)Marshal.SizeOf(typeof(RawKind)));
    new Thread(Look) { IsBackground = true, Priority = ThreadPriority.AboveNormal }.Start(); new Thread(Nap) { IsBackground = true }.Start(); new Thread(Frames) { IsBackground = true }.Start(); new Thread(Listen) { IsBackground = true }.Start();
  }
  protected override void OnPaint(PaintEventArgs e) { if (moving) e.Graphics.FillRectangle(Brushes.White, step * 6 % Math.Max(1, Width - 40), 44, 40, 40); }
  void Nap() { long from = Stopwatch.GetTimestamp(); while (!ended) { Thread.Sleep(1); long now = Stopwatch.GetTimestamp(); if (now - from > starve) lock (gate) { starve = now - from; starved = from; } from = now; } }
  // A pointer of its own: every frame (7 to 8 ms) Windows' pointer is put where the mouse has brought that one since.
  void Frames() { while (!ended) { Thread.Sleep(7); if (mode != "own") continue; int x, y; lock (gate) { x = (int)ownX; y = (int)ownY; } Spot now; if (GetCursorPos(out now) && (now.X != x || now.Y != y)) SetCursorPos(x, y); } }
  // Every change of the pointer's place, looked at without a pause.
  void Look() {
    Spot was = new Spot { X = -1 };
    while (!ended) {
      long from = Stopwatch.GetTimestamp(); Spot now; bool there = GetCursorPos(out now); long took = Stopwatch.GetTimestamp() - from;
      if (took > pause) lock (gate) { pause = took; paused = from; }
      if (there && (now.X != was.X || now.Y != was.Y)) { was = now; lock (gate) trace.Add(new[] { Stopwatch.GetTimestamp(), now.X, now.Y }); } Thread.SpinWait(300);
    }
  }
  string Which(IntPtr device) {
    if (device == IntPtr.Zero) return "injected"; string name; if (names.TryGetValue(device, out name)) return name;
    uint size = 300; var text = new StringBuilder(300); GetRawInputDeviceInfo(device, 0x20000007, text, ref size); name = text.ToString(); return names[device] = name.Length == 0 ? "gone" : name.Replace("\\", "/");
  }
  protected override void WndProc(ref Message m) {
    long at = Stopwatch.GetTimestamp();
    if (m.Msg == 0xFF) {
      RawMouse raw; uint size = (uint)Marshal.SizeOf(typeof(RawMouse)); if (GetRawInputData(m.LParam, 0x10000003, out raw, ref size, 24) != uint.MaxValue && raw.Type == 0) lock (gate) {
        string name = Which(raw.Device); Mouse mouse; if (!mice.TryGetValue(name, out mouse)) mice[name] = mouse = new Mouse(); mouse.Reports++;
        if ((raw.Flags & 1) == 0) { if (mode == "own") { ownX = Math.Max(0, Math.Min(Width - 1, ownX + raw.X * speed)); ownY = Math.Max(0, Math.Min(Height - 1, ownY + raw.Y * speed)); } mouse.X += raw.X; mouse.Y += raw.Y; if (raw.X != 0 || raw.Y != 0) moves.Add("[" + at + "," + raw.X + "," + raw.Y + "]"); } if ((raw.Buttons & 0x155) != 0) mouse.Down++; if ((raw.Buttons & 0x2AA) != 0) mouse.Up++; if ((raw.Buttons & 0x400) != 0) mouse.Wheel += (short)raw.Data; }
    } else if ((m.Msg >= 0x201 && m.Msg <= 0x20A) || m.Msg == 0x20E) {
      long l = m.LParam.ToInt64(); int x = (short)(l & 0xffff), y = (short)(l >> 16 & 0xffff); string what = m.Msg == 0x20A ? "wheel" : m.Msg == 0x20E ? "sideways" : m.Msg == 0x201 || m.Msg == 0x203 ? "left down" : m.Msg == 0x202 ? "left up" : m.Msg == 0x204 || m.Msg == 0x206 ? "right down" : m.Msg == 0x205 ? "right up" : m.Msg == 0x207 || m.Msg == 0x209 ? "middle down" : "middle up";
      lock (gate) events.Add("[" + at + ",\"" + what + "\"," + x + "," + y + "," + (m.Msg == 0x20A || m.Msg == 0x20E ? (short)(m.WParam.ToInt64() >> 16 & 0xffff) : 0) + "]");
    } else if (m.Msg == 0x47) {  // moved in the order of the windows: when, behind which, with which flags, and whether another program did it
      var to = (Place)Marshal.PtrToStructure(m.LParam, typeof(Place)); if ((to.Flags & 4) == 0) { if (order.Count == 24) order.RemoveAt(4); order.Add("[" + (at - born) * 1000 / Stopwatch.Frequency + ",\"" + Whose(to.After) + "\",\"" + to.Flags.ToString("x") + "\"," + (InSendMessage() ? 1 : 0) + "," + (Above() ? 1 : 0) + "]"); }
    } else if (m.Msg == 0x200 && mode == "centre") { Spot now; if (GetCursorPos(out now) && (now.X != Width / 2 || now.Y != Height / 2)) SetCursorPos(Width / 2, Height / 2); }
    base.WndProc(ref m);
  }
  // The window that lies over this one in the middle of the screen; empty when none does. It would get the clicks.
  string Over() {
    var top = WindowFromPoint(new Spot { X = GetSystemMetrics(0) / 2, Y = GetSystemMetrics(1) / 2 }); if (top == own) return ""; var kind = new StringBuilder(200); var title = new StringBuilder(200); GetClassName(top, kind, 200); GetWindowText(top, title, 200);
    return (kind + " '" + title + "'").Replace("\\", "/").Replace("\"", "'");
  }
  // Brings the window to the front, and says how it stood before and what helped. On windows-2022 the settings window of the Host lay over it
  // after the test had clicked and typed at the desktop, and asking to be above all others changed nothing (GitHub 52314046404, 52320252508,
  // 52325129480). A person clicks the part of a window that can be seen, or puts the other one away, and so does this.
  bool Above() { return (GetWindowLong(own, -20) & 8) != 0; }
  bool Up() { return SetWindowPos(own, new IntPtr(-1), 0, 0, 0, 0, 0x13); }
  static string Clean(string s) { return s.Replace("\\", "/").Replace("\"", "'"); }
  static string Whose(IntPtr window) {
    long number = window.ToInt64(); if (number >= -2 && number <= 1) return number.ToString(); uint of; GetWindowThreadProcessId(window, out of); var kind = new StringBuilder(200); GetClassName(window, kind, 200); string who = "?"; try { who = Process.GetProcessById((int)of).ProcessName; } catch (Exception) { } return Clean(who + " " + kind);
  }
  // The windows one can see, from the one in front on: whose, whether above all others, and where.
  string Stack() {
    var all = new List<string>(); for (var w = GetTopWindow(IntPtr.Zero); w != IntPtr.Zero && all.Count < 12; w = GetWindow(w, 2)) { Box b; if (!IsWindowVisible(w) || !GetWindowRect(w, out b) || b.Right <= b.Left || b.Bottom <= b.Top) continue; all.Add("\"" + (w == own ? "THIS" : Whose(w)) + ((GetWindowLong(w, -20) & 8) != 0 ? " topmost " : " ") + b.Left + "," + b.Top + "," + b.Right + "," + b.Bottom + "\""); } return "[" + string.Join(",", all.ToArray()) + "]";
  }
  string Front() {
    bool visible = IsWindowVisible(own), top = Above(); Box box; GetWindowRect(own, out box); string over = Over(), by = "nothing", used = Whose(GetForegroundWindow()), stack = Stack(), moved = "[" + string.Join(",", order.ToArray()) + "]";
    ShowWindow(own, 4); bool done = Up(); int error = done ? 0 : Marshal.GetLastWin32Error(); bool now = Above(); if (Over() == "") by = "topmost"; else { bool may = SetForegroundWindow(own); Up(); if (Over() == "") by = "foreground"; else {
        bool pressed = Press(); for (int n = 0; n < 20 && Over() != ""; n++) { Application.DoEvents(); Thread.Sleep(10); } if (Over() == "") by = pressed ? "click" : "itself";
        else { ShowWindowAsync(GetAncestor(WindowFromPoint(new Spot { X = GetSystemMetrics(0) / 2, Y = GetSystemMetrics(1) / 2 }), 2), 6); for (int n = 0; n < 50 && Over() != ""; n++) { Application.DoEvents(); Thread.Sleep(10); } if (Over() == "") by = "the other one minimised"; } if (may) by += ", foreground did not help"; } }
    return "{\"visible\":" + (visible ? "true" : "false") + ",\"topmost\":" + (top ? "true" : "false") + ",\"place\":[" + box.Left + "," + box.Top + "," + box.Right + "," + box.Bottom + "],\"over\":\"" + over + "\",\"inUse\":\"" + used + "\",\"by\":\"" + by + "\",\"set\":[" + (done ? 1 : 0) + "," + error + "," + (now ? 1 : 0) + "],\"stack\":" + stack + ",\"order\":" + moved + "}";
  }
  // A click on the first place, from the upper right on, where this window can be seen. Windows then makes it the one in use.
  bool Press() {
    int w = GetSystemMetrics(0), h = GetSystemMetrics(1); for (int row = 0; row < 9; row++) for (int column = 0; column < 16; column++) {
      var at = new Spot { X = w - 4 - column * w / 16, Y = 4 + row * h / 9 }; if (WindowFromPoint(at) != own) continue; SetCursorPos(at.X, at.Y); mouse_event(2, 0, 0, 0, UIntPtr.Zero); mouse_event(4, 0, 0, 0, UIntPtr.Zero); return true;
    } return false;
  }
  protected override void OnActivated(EventArgs e) { base.OnActivated(e); if (own != IntPtr.Zero && !Above()) Up(); }
  // What a program does with the pointer: leaves it, hides it, puts it back into the middle after every movement, keeps it on one spot, or in a part
  // of the screen, has one of its own that goes at its own speed, leaves it and drops what another program injects of the mouse, or lets no
  // movement of any mouse through to it.
  void Take(string wanted, double fast) {
    if (wanted == "own") lock (gate) { Spot now; GetCursorPos(out now); ownX = now.X + 0.5; ownY = now.Y + 0.5; speed = fast; } mode = wanted;
    bool hooks = wanted == "drop" || wanted == "keep"; if (hook != IntPtr.Zero && !hooks) { UnhookWindowsHookEx(hook); hook = IntPtr.Zero; } if (hook == IntPtr.Zero && hooks) { dropped = 0; if (drop == null) drop = (int code, IntPtr what, ref Low low) => { if (code < 0 || (mode == "keep" ? what.ToInt64() != 0x200 : (low.Flags & 1) == 0)) return CallNextHookEx(IntPtr.Zero, code, what, ref low); dropped++; return new IntPtr(1); }; hook = SetWindowsHookEx(14, drop, GetModuleHandle(null), 0); if (hook == IntPtr.Zero) throw new Exception("the hook: " + Marshal.GetLastWin32Error()); }
    ClipCursor(IntPtr.Zero); if (hidden != (wanted == "hide")) { hidden = !hidden; if (hidden) Cursor.Hide(); else Cursor.Show(); }
    int x = Width / 2, y = Height / 2; if (wanted == "spot") { var box = new Box { Left = x, Top = y, Right = x + 1, Bottom = y + 1 }; ClipCursor(ref box); } if (wanted == "room") { var box = new Box { Left = x - 320, Top = y - 240, Right = x + 320, Bottom = y + 240 }; ClipCursor(ref box); } if (wanted == "centre") SetCursorPos(x, y);
  }
  string Answer(string line) {
    var words = line.Split(' '); Spot at;
    if (words[0] == "mode") { Invoke(new Action(() => Take(words[1], words.Length > 2 ? double.Parse(words[2], System.Globalization.CultureInfo.InvariantCulture) : 1))); return "{\"now\":" + Stopwatch.GetTimestamp() + ",\"dropped\":" + dropped + "}"; }
    if (words[0] == "moving") { Invoke(new Action(() => { moving = words[1] == "on"; Invalidate(); })); return "{\"now\":" + Stopwatch.GetTimestamp() + "}"; }
    if (words[0] == "front") { string was = "{}"; Invoke(new Action(() => { was = Front(); })); return was; }
    if (words[0] == "quit") { ended = true; BeginInvoke(new Action(Close)); return "{}"; }
    if (words[0] == "at") { GetCursorPos(out at); return "{\"now\":" + Stopwatch.GetTimestamp() + ",\"frequency\":" + Stopwatch.Frequency + ",\"x\":" + at.X + ",\"y\":" + at.Y + ",\"width\":" + GetSystemMetrics(0) + ",\"height\":" + GetSystemMetrics(1) + ",\"topmost\":" + (Above() ? "true" : "false") + ",\"over\":\"" + Over() + "\"}"; }
    lock (gate) {
      var b = new StringBuilder("{\"now\":" + Stopwatch.GetTimestamp() + ",\"pause\":[" + paused + "," + pause + "],\"starve\":[" + starved + "," + starve + "],\"trace\":["); pause = 0; starve = 0; for (int n = 0; n < trace.Count; n++) b.Append(n == 0 ? "[" : ",[").Append(trace[n][0]).Append(',').Append(trace[n][1]).Append(',').Append(trace[n][2]).Append(']');
      b.Append("],\"events\":[").Append(string.Join(",", events.ToArray())).Append("],\"moves\":[").Append(string.Join(",", moves.ToArray())).Append("],\"mice\":{"); bool first = true;
      foreach (var one in mice) { b.Append(first ? "" : ",").Append("\"").Append(one.Key).Append("\":{\"reports\":" + one.Value.Reports + ",\"x\":" + one.Value.X + ",\"y\":" + one.Value.Y + ",\"wheel\":" + one.Value.Wheel + ",\"down\":" + one.Value.Down + ",\"up\":" + one.Value.Up + "}"); first = false; }
      trace.Clear(); events.Clear(); moves.Clear(); mice.Clear(); return b.Append("}}").ToString();
    }
  }
  void Listen() {
    var listener = new TcpListener(IPAddress.Loopback, port); listener.Start();
    while (!ended) try { using (var one = listener.AcceptTcpClient()) { one.NoDelay = true; var read = new StreamReader(one.GetStream()); var write = new StreamWriter(one.GetStream()) { AutoFlush = true, NewLine = "\n" }; string line; while ((line = read.ReadLine()) != null) write.WriteLine(Answer(line)); } } catch (IOException) { } catch (SocketException) { }
  }
}
'@ -ReferencedAssemblies System.Windows.Forms, System.Drawing
[ProbeHold]::Aware()
[Windows.Forms.Application]::Run((New-Object ProbeHold $Port))
