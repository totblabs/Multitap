# The program at the desktop for the test of the mouse lock (hold.mjs): a window over the whole screen that writes down where the pointer
# is, when, and which mouse a click came from, and that treats the pointer as games do. Asked over 127.0.0.1:<Port>, one line, one answer.
#   mode places|hide|centre|spot|room, moving on|off, at, take, quit
param([Parameter(Mandatory)][int]$Port)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
Add-Type @'
using System; using System.Collections.Generic; using System.Diagnostics; using System.Drawing; using System.IO; using System.Net; using System.Net.Sockets; using System.Runtime.InteropServices; using System.Text; using System.Threading; using System.Windows.Forms;
public class ProbeHold : Form {
  [StructLayout(LayoutKind.Sequential)] struct Spot { public int X, Y; }
  [StructLayout(LayoutKind.Sequential)] struct Box { public int Left, Top, Right, Bottom; }
  [StructLayout(LayoutKind.Sequential)] struct RawKind { public ushort Page, Usage; public uint Flags; public IntPtr Window; }
  [StructLayout(LayoutKind.Sequential)] struct RawMouse { public uint Type, Size; public IntPtr Device, Way; public ushort Flags, Pad, Buttons, Data; public uint Raw; public int X, Y; public uint Extra; }
  [DllImport("user32.dll")] static extern bool SetProcessDpiAwarenessContext(IntPtr value);
  [DllImport("user32.dll")] static extern int GetSystemMetrics(int index);
  [DllImport("user32.dll")] static extern bool GetCursorPos(out Spot at);
  [DllImport("user32.dll")] static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] static extern bool ClipCursor(ref Box box);
  [DllImport("user32.dll")] static extern bool ClipCursor(IntPtr none);
  [DllImport("user32.dll")] static extern bool RegisterRawInputDevices(RawKind[] kinds, uint count, uint size);
  [DllImport("user32.dll")] static extern uint GetRawInputData(IntPtr input, uint what, out RawMouse data, ref uint size, uint header);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern uint GetRawInputDeviceInfo(IntPtr device, uint what, StringBuilder name, ref uint size);
  [DllImport("winmm.dll")] static extern uint timeBeginPeriod(uint ms);
  public static void Aware() { SetProcessDpiAwarenessContext(new IntPtr(-4)); timeBeginPeriod(1); }
  sealed class Mouse { public long Reports, X, Y, Wheel, Down, Up; }
  readonly object gate = new object(); readonly List<long[]> trace = new List<long[]>(); readonly List<string> events = new List<string>(), moves = new List<string>(); readonly Dictionary<IntPtr, string> names = new Dictionary<IntPtr, string>(); readonly Dictionary<string, Mouse> mice = new Dictionary<string, Mouse>();
  readonly System.Windows.Forms.Timer timer = new System.Windows.Forms.Timer(); readonly int port; int step; bool moving, hidden; string mode = "places"; volatile bool ended;
  long pause, paused;  // the longest that one look at the pointer took: then Windows itself stood still, for every program
  long starve, starved;  // the longest a thread of ordinary priority that sleeps a millisecond at a time was away: then the processor was taken
  public ProbeHold(int port) {
    this.port = port; Text = "Multitap probe hold"; FormBorderStyle = FormBorderStyle.None; TopMost = true; StartPosition = FormStartPosition.Manual; DoubleBuffered = true; ResizeRedraw = true; BackColor = Color.FromArgb(24, 32, 48);
    timer.Interval = 15; timer.Tick += (s, e) => { step++; if (step % 10 == 1) Fit(); if (moving) Invalidate(new Rectangle(0, 40, Width, 48)); }; timer.Start(); Fit();
  }
  void Fit() { var all = new Rectangle(0, 0, GetSystemMetrics(0), GetSystemMetrics(1)); if (Bounds != all) Bounds = all; }
  protected override void OnHandleCreated(EventArgs e) {
    base.OnHandleCreated(e); RegisterRawInputDevices(new[] { new RawKind { Page = 1, Usage = 2, Flags = 0x100, Window = Handle } }, 1, (uint)Marshal.SizeOf(typeof(RawKind)));
    new Thread(Look) { IsBackground = true, Priority = ThreadPriority.AboveNormal }.Start(); new Thread(Nap) { IsBackground = true }.Start(); new Thread(Listen) { IsBackground = true }.Start();
  }
  protected override void OnPaint(PaintEventArgs e) { if (moving) e.Graphics.FillRectangle(Brushes.White, step * 6 % Math.Max(1, Width - 40), 44, 40, 40); }
  void Nap() { long from = Stopwatch.GetTimestamp(); while (!ended) { Thread.Sleep(1); long now = Stopwatch.GetTimestamp(); if (now - from > starve) lock (gate) { starve = now - from; starved = from; } from = now; } }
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
        if ((raw.Flags & 1) == 0) { mouse.X += raw.X; mouse.Y += raw.Y; if (raw.X != 0 || raw.Y != 0) moves.Add("[" + at + "," + raw.X + "," + raw.Y + "]"); } if ((raw.Buttons & 0x155) != 0) mouse.Down++; if ((raw.Buttons & 0x2AA) != 0) mouse.Up++; if ((raw.Buttons & 0x400) != 0) mouse.Wheel += (short)raw.Data; }
    } else if ((m.Msg >= 0x201 && m.Msg <= 0x20A) || m.Msg == 0x20E) {
      long l = m.LParam.ToInt64(); int x = (short)(l & 0xffff), y = (short)(l >> 16 & 0xffff); string what = m.Msg == 0x20A ? "wheel" : m.Msg == 0x20E ? "sideways" : m.Msg == 0x201 || m.Msg == 0x203 ? "left down" : m.Msg == 0x202 ? "left up" : m.Msg == 0x204 || m.Msg == 0x206 ? "right down" : m.Msg == 0x205 ? "right up" : m.Msg == 0x207 || m.Msg == 0x209 ? "middle down" : "middle up";
      lock (gate) events.Add("[" + at + ",\"" + what + "\"," + x + "," + y + "," + (m.Msg == 0x20A || m.Msg == 0x20E ? (short)(m.WParam.ToInt64() >> 16 & 0xffff) : 0) + "]");
    } else if (m.Msg == 0x200 && mode == "centre") { Spot now; if (GetCursorPos(out now) && (now.X != Width / 2 || now.Y != Height / 2)) SetCursorPos(Width / 2, Height / 2); }
    base.WndProc(ref m);
  }
  // What a program does with the pointer: leaves it, hides it, puts it back into the middle after every movement, keeps it on one spot, or in a part of the screen.
  void Take(string wanted) {
    mode = wanted; ClipCursor(IntPtr.Zero); if (hidden != (wanted == "hide")) { hidden = !hidden; if (hidden) Cursor.Hide(); else Cursor.Show(); }
    int x = Width / 2, y = Height / 2; if (wanted == "spot") { var box = new Box { Left = x, Top = y, Right = x + 1, Bottom = y + 1 }; ClipCursor(ref box); } if (wanted == "room") { var box = new Box { Left = x - 320, Top = y - 240, Right = x + 320, Bottom = y + 240 }; ClipCursor(ref box); } if (wanted == "centre") SetCursorPos(x, y);
  }
  string Answer(string line) {
    var words = line.Split(' '); Spot at;
    if (words[0] == "mode") { Invoke(new Action(() => Take(words[1]))); return "{\"now\":" + Stopwatch.GetTimestamp() + "}"; }
    if (words[0] == "moving") { Invoke(new Action(() => { moving = words[1] == "on"; Invalidate(); })); return "{\"now\":" + Stopwatch.GetTimestamp() + "}"; }
    if (words[0] == "quit") { ended = true; BeginInvoke(new Action(Close)); return "{}"; }
    if (words[0] == "at") { GetCursorPos(out at); return "{\"now\":" + Stopwatch.GetTimestamp() + ",\"frequency\":" + Stopwatch.Frequency + ",\"x\":" + at.X + ",\"y\":" + at.Y + ",\"width\":" + GetSystemMetrics(0) + ",\"height\":" + GetSystemMetrics(1) + "}"; }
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
