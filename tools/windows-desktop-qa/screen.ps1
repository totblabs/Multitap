# The picture on the test desktop: red, green / blue, yellow quarters and a white square that walks along the middle
# line. It writes down what reaches it (keys, buttons), its own size and when it had drawn itself in that size
# (milliseconds since 1970): <out>\screen-events.txt, one JSON line each.
# -Small: 240 x 160 in the corner above, so that other windows have the rest; while <out>\busy exists 640 x 400 of a
# detailed picture that slides by, which takes a real amount of data.
param([Parameter(Mandatory)][string]$Out, [switch]$Small)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
Add-Type @'
using System; using System.Drawing; using System.Windows.Forms; using System.IO; using System.Runtime.InteropServices;
public class ProbeScreen : Form {
  [DllImport("user32.dll")] static extern bool SetProcessDpiAwarenessContext(IntPtr value);
  public static void Aware() { SetProcessDpiAwarenessContext(new IntPtr(-4)); }
  [DllImport("user32.dll")] static extern int GetSystemMetrics(int index);
  [DllImport("user32.dll")] static extern bool SetWindowPos(IntPtr window, IntPtr after, int x, int y, int w, int h, uint flags);
  // Asked of Windows each time: Screen.PrimaryScreen keeps what it read and misses a change that comes while this program starts.
  static Rectangle Whole { get { return new Rectangle(0, 0, GetSystemMetrics(0), GetSystemMetrics(1)); } }
  readonly string file; readonly bool small; readonly System.Windows.Forms.Timer timer = new System.Windows.Forms.Timer(); int step; Size last; Bitmap busy; readonly string busyFile;
  public ProbeScreen(string file, bool small) {
    this.file = file; this.small = small; busyFile = Path.Combine(Path.GetDirectoryName(file), "busy"); Text = "Multitap probe screen"; FormBorderStyle = FormBorderStyle.None; TopMost = true; KeyPreview = true;
    // ResizeRedraw: what it draws depends on its size. When Windows made it smaller and larger again between two looks of Fit, it was asked only
    // for the new parts, and the band drawn meanwhile stayed (GitHub 52081336344, 52081535579, 52081608413).
    StartPosition = FormStartPosition.Manual; DoubleBuffered = true; ResizeRedraw = true; Fit();
    timer.Interval = 16; timer.Tick += (s, e) => { step++; if (step % 3 == 0) Fit(); if (busy != null) Invalidate(); else Invalidate(new Rectangle(0, Height / 2 - Side, Width, Side * 2)); }; timer.Start();
    KeyDown += (s, e) => Write("key", (int)e.KeyCode, true); KeyUp += (s, e) => Write("key", (int)e.KeyCode, false);
    MouseDown += (s, e) => Press(e, true); MouseUp += (s, e) => Press(e, false);
  }
  int Side { get { return Math.Max(16, Height / 18); } }
  // Coloured fields, small text and grain, as a photograph beside a document has them. The same picture every time.
  static Bitmap Detail() {
    var p = new Bitmap(2560, 400, System.Drawing.Imaging.PixelFormat.Format32bppPArgb); var random = new Random(1);
    for (int y = 0; y < 400; y++) for (int x = 0; x < 2560; x++) { int grain = random.Next(24); p.SetPixel(x, y, Color.FromArgb((x / 7 + y) % 200 + grain, (x / 3 + y * 2) % 200 + grain, (x + y / 2) % 200 + grain)); }
    using (var g = Graphics.FromImage(p)) using (var font = new Font("Segoe UI", 11)) for (int y = 8; y < 400; y += 24) for (int x = y % 48 * 4; x < 2560; x += 330) g.DrawString("The quick brown fox " + x + " jumps over " + y, font, (x / 330 + y / 24) % 2 == 0 ? Brushes.White : Brushes.Black, x, y);
    return p;
  }
  // The small picture stays above the windows that open later, whatever Windows did to its place meanwhile.
  void Fit() { if (small && step % 30 == 0 && IsHandleCreated) SetWindowPos(Handle, new IntPtr(-1), 0, 0, 0, 0, 0x13);
    if (small && step % 30 == 0 && File.Exists(busyFile) != (busy != null)) { if (busy == null) busy = Detail(); else { busy.Dispose(); busy = null; } Invalidate(); }
    var b = Whole; var at = busy != null ? new Rectangle(b.X, b.Y, 640, 400) : small ? new Rectangle(b.X, b.Y, 240, 160) : b; if (Bounds != at) Bounds = at; if (last != b.Size) { last = b.Size; Line("{\"event\":\"size\",\"width\":" + b.Width + ",\"height\":" + b.Height + ",\"screens\":" + GetSystemMetrics(80) + "}"); Invalidate(); } }
  void Write(string what, int code, bool down) { Line("{\"event\":\"" + what + "\",\"code\":" + code + ",\"down\":" + (down ? "true" : "false") + "}"); }
  void Press(MouseEventArgs e, bool down) { Line("{\"event\":\"button\",\"button\":\"" + e.Button + "\",\"x\":" + e.X + ",\"y\":" + e.Y + ",\"down\":" + (down ? "true" : "false") + "}"); }
  void Line(string value) { File.AppendAllText(file, value + "\n"); }
  Size drawn;
  protected override void OnPaint(PaintEventArgs e) {
    Draw(e); if (drawn == Size || small) return; drawn = Size;
    BeginInvoke(new Action(() => Line("{\"event\":\"painted\",\"width\":" + drawn.Width + ",\"height\":" + drawn.Height + ",\"at\":" + DateTimeOffset.UtcNow.ToUnixTimeMilliseconds() + "}")));
  }
  void Draw(PaintEventArgs e) {
    int w = Width, h = Height; var g = e.Graphics;
    if (busy != null) { int from = step * 6 % busy.Width; g.CompositingMode = System.Drawing.Drawing2D.CompositingMode.SourceCopy; g.DrawImageUnscaled(busy, -from, 0); if (from > busy.Width - w) g.DrawImageUnscaled(busy, busy.Width - from, 0); return; }
    g.FillRectangle(Brushes.Red, 0, 0, w / 2, h / 2); g.FillRectangle(Brushes.Lime, w / 2, 0, w - w / 2, h / 2);
    g.FillRectangle(Brushes.Blue, 0, h / 2, w / 2, h - h / 2); g.FillRectangle(Brushes.Yellow, w / 2, h / 2, w - w / 2, h - h / 2);
    g.FillRectangle(Brushes.White, (step * 4) % Math.Max(1, w - Side), h / 2 - Side / 2, Side, Side);
  }
}
'@ -ReferencedAssemblies System.Windows.Forms, System.Drawing
[ProbeScreen]::Aware()
[Windows.Forms.Application]::Run((New-Object ProbeScreen (Join-Path $Out 'screen-events.txt'), ([bool]$Small)))
