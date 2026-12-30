# The program at the desktop for the test of the pen (pen.mjs): a window over the whole screen that writes down what Windows gives it of a
# pointer (which kind, where, whether it touches, how hard, how it leans, its buttons) and of the mouse Windows makes of it, with a plain list
# in it that a pen can pan. Asked over 127.0.0.1:<Port>, one line, one answer.
#   at, front, take, quit
# ASCII only (Windows PowerShell reads a file without a mark as ANSI).
param([Parameter(Mandatory)][int]$Port)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
Add-Type @'
using System; using System.Collections.Generic; using System.Diagnostics; using System.Drawing; using System.IO; using System.Net; using System.Net.Sockets; using System.Runtime.InteropServices; using System.Text; using System.Threading; using System.Windows.Forms;
public class ProbePen : Form {
  [StructLayout(LayoutKind.Sequential)] public struct Spot { public int X, Y; }
  [StructLayout(LayoutKind.Sequential)] struct Box { public int Left, Top, Right, Bottom; }
  [StructLayout(LayoutKind.Sequential)] struct PointerInfo {
    public uint Type, Id, Frame, Flags; public IntPtr Device, Target; public Spot Pixel, Himetric, PixelRaw, HimetricRaw;
    public uint Time, History; public int Data; public uint Keys; public ulong Counter; public uint Change;
  }
  [StructLayout(LayoutKind.Sequential)] struct PenInfo { public PointerInfo Pointer; public uint PenFlags, Mask, Pressure, Rotation; public int TiltX, TiltY; }
  [DllImport("user32.dll")] static extern bool SetProcessDpiAwarenessContext(IntPtr value);
  [DllImport("user32.dll")] static extern int GetSystemMetrics(int index);
  [DllImport("user32.dll")] static extern bool GetCursorPos(out Spot at);
  [StructLayout(LayoutKind.Sequential)] struct CursorInfo { public int Size, Flags; public IntPtr Cursor; public Spot At; }
  [DllImport("user32.dll")] static extern bool GetCursorInfo(ref CursorInfo info);
  [DllImport("user32.dll", EntryPoint = "LoadCursorW")] static extern IntPtr LoadCursor(IntPtr instance, IntPtr name);
  [DllImport("user32.dll")] static extern IntPtr GetCapture();
  [DllImport("user32.dll")] static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] static extern IntPtr WindowFromPoint(Spot at);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr window);
  [DllImport("user32.dll")] static extern bool IsChild(IntPtr parent, IntPtr window);
  [DllImport("user32.dll")] static extern int GetWindowLong(IntPtr window, int index);
  [DllImport("user32.dll")] static extern bool GetWindowRect(IntPtr window, out Box box);
  [DllImport("user32.dll")] static extern bool ShowWindow(IntPtr window, int how);
  [DllImport("user32.dll", SetLastError = true)] static extern bool SetWindowPos(IntPtr window, IntPtr after, int x, int y, int w, int h, uint flags);
  [DllImport("user32.dll")] static extern IntPtr GetAncestor(IntPtr window, uint which);
  [DllImport("user32.dll")] static extern bool ShowWindowAsync(IntPtr window, int how);
  [DllImport("user32.dll")] static extern bool SetForegroundWindow(IntPtr window);
  [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr window, out uint process);
  [DllImport("user32.dll")] static extern void mouse_event(uint flags, int x, int y, uint data, UIntPtr extra);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetWindowText(IntPtr window, StringBuilder text, int most);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassName(IntPtr window, StringBuilder text, int most);
  [DllImport("user32.dll", SetLastError = true)] static extern bool GetPointerType(uint id, out uint type);
  [DllImport("user32.dll", SetLastError = true)] static extern bool GetPointerInfo(uint id, out PointerInfo info);
  [DllImport("user32.dll", SetLastError = true)] static extern bool GetPointerPenInfo(uint id, out PenInfo info);
  [DllImport("winmm.dll")] static extern uint timeBeginPeriod(uint ms);
  static readonly int[] cursorsOfWindows = { 32512, 32650, 32631, 32513, 32514 };
  static int Which(IntPtr cursor) { if (cursor != IntPtr.Zero) for (int i = 0; i < cursorsOfWindows.Length; i++) if (cursor == LoadCursor(IntPtr.Zero, new IntPtr(cursorsOfWindows[i]))) return i + 1; return 0; }
  public static void Aware() { SetProcessDpiAwarenessContext(new IntPtr(-4)); timeBeginPeriod(1); }

  static readonly object gate = new object(); static readonly List<string> events = new List<string>(); static long dropped;
  static string Kind(int message) {
    switch (message) {
      case 0x0245: return "update"; case 0x0246: return "down"; case 0x0247: return "up"; case 0x0249: return "enter"; case 0x024A: return "leave";
      case 0x0201: return "left down"; case 0x0202: return "left up"; case 0x0203: return "left double"; case 0x0204: return "right down"; case 0x0205: return "right up"; case 0x0206: return "right double";
      case 0x007B: return "menu"; case 0x020A: return "wheel"; case 0x0115: return "scroll"; case 0x0240: return "touch";
    }
    return null;
  }
  // One row for each of them: when, whose window, what, the pointer's kind (1 any, 2 touch, 3 pen, 4 mouse; 0 for the mouse's own messages),
  // its flags, where on the screen, and of a pen its flags, what it tells (mask), how hard it presses (0..1024) and how it leans.
  public static void See(Control who, string name, ref Message m) {
    string what = Kind(m.Msg); if (what == null) return; long at = Stopwatch.GetTimestamp(); string row;
    if (m.Msg >= 0x0245 && m.Msg <= 0x024A) {
      uint id = (uint)(m.WParam.ToInt64() & 0xffff), type = 0; GetPointerType(id, out type); PenInfo pen = new PenInfo(); PointerInfo any = new PointerInfo(); bool have = type == 3 ? GetPointerPenInfo(id, out pen) : GetPointerInfo(id, out any); if (type == 3) any = pen.Pointer;
      row = "[" + at + ",\"" + name + "\",\"" + what + "\"," + type + "," + (have ? any.Flags : 0) + "," + (have ? any.Pixel.X : -1) + "," + (have ? any.Pixel.Y : -1) + "," + pen.PenFlags + "," + pen.Mask + "," + pen.Pressure + "," + pen.TiltX + "," + pen.TiltY + "]";
    } else if (m.Msg == 0x7B || m.Msg == 0x115 || m.Msg == 0x240) {
      row = "[" + at + ",\"" + name + "\",\"" + what + "\",0,0,-1,-1,0,0,0,0,0]";
    } else {
      long l = m.LParam.ToInt64(); var p = new Point((short)(l & 0xffff), (short)(l >> 16 & 0xffff)); if (m.Msg != 0x20A) p = who.PointToScreen(p);
      row = "[" + at + ",\"" + name + "\",\"" + what + "\",0,0," + p.X + "," + p.Y + ",0,0,0,0,0]";
    }
    lock (gate) { if (events.Count < 6000) events.Add(row); else dropped++; }
  }
  class SeenList : ListBox { protected override void WndProc(ref Message m) { See(this, "list", ref m); base.WndProc(ref m); } }
  protected override void WndProc(ref Message m) { See(this, "pad", ref m); base.WndProc(ref m); }

  readonly System.Windows.Forms.Timer timer = new System.Windows.Forms.Timer(); readonly int port; volatile bool ended; IntPtr own; readonly SeenList list = new SeenList();
  public ProbePen(int port) {
    this.port = port; Text = "Multitap probe pen"; FormBorderStyle = FormBorderStyle.None; TopMost = true; StartPosition = FormStartPosition.Manual; BackColor = Color.FromArgb(24, 32, 48);
    list.IntegralHeight = false; list.Font = new Font("Segoe UI", 11f); list.BorderStyle = BorderStyle.None; for (int n = 1; n <= 400; n++) list.Items.Add("line " + n); Controls.Add(list);
    timer.Interval = 150; timer.Tick += (s, e) => Fit(); timer.Start(); Fit();
  }
  // The list fills the left third; the rest of the window is the pad.
  void Fit() { var all = new Rectangle(0, 0, GetSystemMetrics(0), GetSystemMetrics(1)); if (Bounds != all) Bounds = all; var third = new Rectangle(60, 60, Math.Max(200, all.Width / 3 - 60), Math.Max(200, all.Height - 120)); if (list.Bounds != third) list.Bounds = third; }
  protected override void OnHandleCreated(EventArgs e) { base.OnHandleCreated(e); own = Handle; new Thread(Listen) { IsBackground = true }.Start(); }

  // The window that lies over this one in the middle of the screen; empty when none does. It would get the pen.
  string Over() {
    var top = WindowFromPoint(new Spot { X = GetSystemMetrics(0) * 2 / 3, Y = GetSystemMetrics(1) / 2 }); if (top == own || IsChild(own, top)) return ""; var kind = new StringBuilder(200); var title = new StringBuilder(200); GetClassName(top, kind, 200); GetWindowText(top, title, 200);
    return (kind + " '" + title + "'").Replace("\\", "/").Replace("\"", "'");
  }
  bool Above() { return (GetWindowLong(own, -20) & 8) != 0; }
  bool Up() { return SetWindowPos(own, new IntPtr(-1), 0, 0, 0, 0, 0x13); }
  static string Whose(IntPtr window) {
    uint of; GetWindowThreadProcessId(window, out of); var kind = new StringBuilder(200); GetClassName(window, kind, 200); string who = "?"; try { who = Process.GetProcessById((int)of).ProcessName; } catch (Exception) { } return (who + " " + kind).Replace("\\", "/").Replace("\"", "'");
  }
  // Brings the window to the front as hold.ps1 does, and says what helped: asking to be above all others, asking to be the one in use, a click
  // on a part of it that can be seen, or the other window put away.
  string Front() {
    string over = Over(), by = "nothing", used = Whose(GetForegroundWindow());
    ShowWindow(own, 4); Up(); if (Over() == "") by = "topmost"; else { SetForegroundWindow(own); Up(); if (Over() == "") by = "foreground"; else {
        bool pressed = Press(); for (int n = 0; n < 20 && Over() != ""; n++) { Application.DoEvents(); Thread.Sleep(10); } if (Over() == "") by = pressed ? "click" : "itself";
        else { ShowWindowAsync(GetAncestor(WindowFromPoint(new Spot { X = GetSystemMetrics(0) * 2 / 3, Y = GetSystemMetrics(1) / 2 }), 2), 6); for (int n = 0; n < 50 && Over() != ""; n++) { Application.DoEvents(); Thread.Sleep(10); } if (Over() == "") by = "the other one minimised"; } } }
    return "{\"over\":\"" + over + "\",\"inUse\":\"" + used + "\",\"by\":\"" + by + "\"}";
  }
  bool Press() {
    int w = GetSystemMetrics(0), h = GetSystemMetrics(1); for (int row = 0; row < 9; row++) for (int column = 0; column < 8; column++) {
      var at = new Spot { X = w - 4 - column * w / 16, Y = 4 + row * h / 9 }; if (WindowFromPoint(at) != own) continue; SetCursorPos(at.X, at.Y); mouse_event(2, 0, 0, 0, UIntPtr.Zero); mouse_event(4, 0, 0, 0, UIntPtr.Zero); return true;
    } return false;
  }
  protected override void OnActivated(EventArgs e) { base.OnActivated(e); if (own != IntPtr.Zero && !Above()) Up(); }
  string State() {
    int top = 0, chosen = -1; Rectangle box = Rectangle.Empty; int line = 0; bool held = false; Invoke(new Action(() => { top = list.TopIndex; chosen = list.SelectedIndex; box = list.RectangleToScreen(list.ClientRectangle); line = list.ItemHeight; held = GetCapture() != IntPtr.Zero; })); Spot at; GetCursorPos(out at);
    // Windows' own word of the cursor: flags (1 shown, 2 put away for a pen or a finger, 0 hidden), whether there is a picture, and which
    // of Windows' own it is (1 the arrow, 2 the arrow with the ring of a program that starts, 3 the pen, 4 the text beam, 5 the ring; 0 another).
    var cursor = new CursorInfo(); cursor.Size = Marshal.SizeOf(typeof(CursorInfo)); bool read = GetCursorInfo(ref cursor);
    string said = "[" + (read ? cursor.Flags : -1) + "," + (cursor.Cursor != IntPtr.Zero ? 1 : 0) + "," + Which(cursor.Cursor) + "," + (held ? 1 : 0) + "]";
    return "\"cursor\":" + said + ",\"now\":" + Stopwatch.GetTimestamp() + ",\"frequency\":" + Stopwatch.Frequency + ",\"x\":" + at.X + ",\"y\":" + at.Y + ",\"width\":" + GetSystemMetrics(0) + ",\"height\":" + GetSystemMetrics(1) + ",\"digitizer\":" + GetSystemMetrics(94) + ",\"list\":[" + box.Left + "," + box.Top + "," + box.Right + "," + box.Bottom + "],\"line\":" + line + ",\"top\":" + top + ",\"chosen\":" + chosen;
  }
  string Answer(string line) {
    var words = line.Split(' ');
    if (words[0] == "front") { string was = "{}"; Invoke(new Action(() => { was = Front(); })); return was; }
    if (words[0] == "quit") { ended = true; BeginInvoke(new Action(Close)); return "{}"; }
    if (words[0] == "at") { string over = ""; Invoke(new Action(() => { over = Over(); })); return "{" + State() + ",\"over\":\"" + over + "\"}"; }
    if (words[0] == "list") { int to = int.Parse(words[1]); Invoke(new Action(() => { list.ClearSelected(); list.TopIndex = to; })); return "{" + State() + "}"; }
    string state = State(); lock (gate) { string all = "{" + state + ",\"dropped\":" + dropped + ",\"events\":[" + string.Join(",", events.ToArray()) + "]}"; events.Clear(); dropped = 0; return all; }
  }
  void Listen() {
    var listener = new TcpListener(IPAddress.Loopback, port); listener.Start();
    while (!ended) try { using (var one = listener.AcceptTcpClient()) { one.NoDelay = true; var read = new StreamReader(one.GetStream()); var write = new StreamWriter(one.GetStream()) { AutoFlush = true, NewLine = "\n" }; string line; while ((line = read.ReadLine()) != null) write.WriteLine(Answer(line)); } } catch (IOException) { } catch (SocketException) { }
  }
}
'@ -ReferencedAssemblies System.Windows.Forms, System.Drawing
[ProbePen]::Aware()
[Windows.Forms.Application]::Run((New-Object ProbePen $Port))
