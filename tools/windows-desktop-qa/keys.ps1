# The program at the desktop for the test of the keyboard (keys.mjs): a window over the whole screen that takes keys in the three ways games do:
# raw input (which key, from which place), Windows' messages, and looking again and again whether a key is down (GetAsyncKeyState).
# Asked over 127.0.0.1:<Port>, one line, one answer.
#   at, front, take, layout <hex>, quit
# ASCII only (Windows PowerShell reads a file without a mark as ANSI).
param([Parameter(Mandatory)][int]$Port)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
Add-Type @'
using System; using System.Collections.Generic; using System.Diagnostics; using System.Drawing; using System.IO; using System.Net; using System.Net.Sockets; using System.Runtime.InteropServices; using System.Text; using System.Threading; using System.Windows.Forms;
public class ProbeKeys : Form {
  [StructLayout(LayoutKind.Sequential)] struct Spot { public int X, Y; }
  [StructLayout(LayoutKind.Sequential)] struct RawKind { public ushort Page, Usage; public uint Flags; public IntPtr Window; }
  [StructLayout(LayoutKind.Sequential)] struct RawKey { public uint Type, Size; public IntPtr Device, Way; public ushort Make, Flags, Reserved, Key; public uint Message, Extra; }
  [DllImport("user32.dll")] static extern bool SetProcessDpiAwarenessContext(IntPtr value);
  [DllImport("user32.dll")] static extern int GetSystemMetrics(int index);
  [DllImport("user32.dll")] static extern IntPtr WindowFromPoint(Spot at);
  [DllImport("user32.dll")] static extern IntPtr GetAncestor(IntPtr window, uint which);
  [DllImport("user32.dll")] static extern bool ShowWindowAsync(IntPtr window, int how);
  [DllImport("user32.dll")] static extern bool SetWindowPos(IntPtr window, IntPtr after, int x, int y, int w, int h, uint flags);
  [DllImport("user32.dll")] static extern bool SetForegroundWindow(IntPtr window);
  [DllImport("user32.dll")] static extern bool SetCursorPos(int x, int y);
  [DllImport("user32.dll")] static extern void mouse_event(uint flags, int x, int y, uint data, UIntPtr extra);
  [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassName(IntPtr window, StringBuilder text, int most);
  [DllImport("user32.dll")] static extern bool RegisterRawInputDevices(RawKind[] kinds, uint count, uint size);
  [DllImport("user32.dll")] static extern uint GetRawInputData(IntPtr input, uint what, out RawKey data, ref uint size, uint header);
  [DllImport("user32.dll")] static extern short GetAsyncKeyState(int key);
  [DllImport("user32.dll")] static extern short GetKeyState(int key);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern IntPtr LoadKeyboardLayout(string name, uint flags);
  [DllImport("user32.dll")] static extern IntPtr GetKeyboardLayout(uint thread);
  [DllImport("winmm.dll")] static extern uint timeBeginPeriod(uint ms);
  public static void Aware() { SetProcessDpiAwarenessContext(new IntPtr(-4)); timeBeginPeriod(1); }
  readonly object gate = new object(); readonly List<string> events = new List<string>(); readonly int port; volatile bool ended; IntPtr own; readonly System.Windows.Forms.Timer timer = new System.Windows.Forms.Timer();
  public ProbeKeys(int port) {
    this.port = port; Text = "Multitap probe keys"; FormBorderStyle = FormBorderStyle.None; TopMost = true; StartPosition = FormStartPosition.Manual; BackColor = Color.FromArgb(24, 32, 48); ImeMode = ImeMode.On;
    timer.Interval = 150; timer.Tick += (s, e) => Fit(); timer.Start(); Fit();
  }
  void Fit() { var all = new Rectangle(0, 0, GetSystemMetrics(0), GetSystemMetrics(1)); if (Bounds != all) Bounds = all; }
  void Add(string row) { lock (gate) if (events.Count < 20000) events.Add("[" + Stopwatch.GetTimestamp() + "," + row + "]"); }
  protected override void OnHandleCreated(EventArgs e) {
    base.OnHandleCreated(e); own = Handle; RegisterRawInputDevices(new[] { new RawKind { Page = 1, Usage = 6, Flags = 0, Window = Handle } }, 1, (uint)Marshal.SizeOf(typeof(RawKind)));
    new Thread(Look) { IsBackground = true, Priority = ThreadPriority.AboveNormal }.Start(); new Thread(Listen) { IsBackground = true }.Start();
  }
  // As a game's own loop does: every key, 500 times a second.
  void Look() { var was = new bool[256]; while (!ended) { for (int key = 7; key < 255; key++) { bool down = (GetAsyncKeyState(key) & 0x8000) != 0; if (down != was[key]) { was[key] = down; Add("\"look\"," + key + "," + (down ? 1 : 0) + ",0,0"); } } Thread.Sleep(2); } }
  // Rows: "raw" with the key, 1 for down, its place and whether E0 stood before it; "said" (Windows' messages) the same; "look" the key and 1 for down.
  protected override void WndProc(ref Message m) {
    if (m.Msg == 0xFF) {
      RawKey raw; uint size = (uint)Marshal.SizeOf(typeof(RawKey)); if (GetRawInputData(m.LParam, 0x10000003, out raw, ref size, 24) != uint.MaxValue && raw.Type == 1) Add("\"raw\"," + raw.Key + "," + ((raw.Flags & 1) == 0 ? 1 : 0) + "," + raw.Make + "," + ((raw.Flags & 2) != 0 ? 1 : 0));
    } else if (m.Msg >= 0x100 && m.Msg <= 0x105 && m.Msg != 0x102 && m.Msg != 0x103) {
      long l = m.LParam.ToInt64(); Add("\"said\"," + m.WParam.ToInt64() + "," + (m.Msg == 0x100 || m.Msg == 0x104 ? 1 : 0) + "," + (l >> 16 & 0xff) + "," + (l >> 24 & 1));
      if (m.Msg >= 0x104) return;  // a menu of the window, or its end, is not asked for
    } else if (m.Msg == 0x112 && (m.WParam.ToInt64() & 0xfff0) == 0xF100) return;
    base.WndProc(ref m);
  }
  string Over() {
    var top = WindowFromPoint(new Spot { X = GetSystemMetrics(0) / 2, Y = GetSystemMetrics(1) / 2 }); if (top == own && GetForegroundWindow() == own) return ""; var kind = new StringBuilder(200); GetClassName(top == own ? GetForegroundWindow() : top, kind, 200); return kind.ToString().Replace("\\", "/").Replace("\"", "'") + (top == own ? " has the keyboard" : "");
  }
  // The window in its middle is put away; and where Windows does not give the keyboard to a program that only asks for it (it is on top and
  // another has the keyboard), a click on it gets it, as a hand would.
  string Front() { string over = Over(); SetWindowPos(own, new IntPtr(-1), 0, 0, 0, 0, 0x13); SetForegroundWindow(own); Activate(); var top = WindowFromPoint(new Spot { X = GetSystemMetrics(0) / 2, Y = GetSystemMetrics(1) / 2 }); if (top != own) ShowWindowAsync(GetAncestor(top, 2), 6); else if (Over() != "") { SetCursorPos(GetSystemMetrics(0) / 2, GetSystemMetrics(1) / 2); mouse_event(2, 0, 0, 0, UIntPtr.Zero); mouse_event(4, 0, 0, 0, UIntPtr.Zero); } return "{\"over\":\"" + over + "\"}"; }
  string State() { return "\"now\":" + Stopwatch.GetTimestamp() + ",\"frequency\":" + Stopwatch.Frequency + ",\"width\":" + GetSystemMetrics(0) + ",\"height\":" + GetSystemMetrics(1); }
  string Answer(string line) {
    var words = line.Split(' '); string said = "";
    if (words[0] == "front") { Invoke(new Action(() => { said = Front(); })); return said; }
    if (words[0] == "at") { Invoke(new Action(() => { said = "{" + State() + ",\"over\":\"" + Over() + "\",\"numLock\":" + (GetKeyState(0x90) & 1) + "}"; })); return said; }
    if (words[0] == "layout") { Invoke(new Action(() => { LoadKeyboardLayout(words[1], 1); Application.DoEvents(); said = "{\"layout\":\"" + (GetKeyboardLayout(0).ToInt64() & 0xffffffff).ToString("x8") + "\"}"; })); return said; }
    if (words[0] == "quit") { ended = true; BeginInvoke(new Action(Close)); return "{}"; }
    Invoke(new Action(() => { })); lock (gate) { said = "{" + State() + ",\"events\":[" + string.Join(",", events.ToArray()) + "]}"; events.Clear(); } return said;
  }
  void Listen() {
    var listener = new TcpListener(IPAddress.Loopback, port); listener.Start();
    while (!ended) try { using (var one = listener.AcceptTcpClient()) { one.NoDelay = true; var read = new StreamReader(one.GetStream()); var write = new StreamWriter(one.GetStream()) { AutoFlush = true, NewLine = "\n" }; string line; while ((line = read.ReadLine()) != null) write.WriteLine(Answer(line)); } } catch (IOException) { }
  }
}
'@ -ReferencedAssemblies System.Windows.Forms, System.Drawing
[ProbeKeys]::Aware()
[Windows.Forms.Application]::Run((New-Object ProbeKeys $Port))
