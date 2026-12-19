# The picture on the test desktop: red, green / blue, yellow quarters and a white square that walks along the middle
# line. It writes down what reaches it (keys, buttons) and its own size: <out>\screen-events.txt, one JSON line each.
# -Small: 240 x 160 in the corner above, so that other windows have the rest.
param([Parameter(Mandatory)][string]$Out, [switch]$Small)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
Add-Type @'
using System; using System.Drawing; using System.Windows.Forms; using System.IO; using System.Runtime.InteropServices;
public class ProbeScreen : Form {
  [DllImport("user32.dll")] static extern bool SetProcessDpiAwarenessContext(IntPtr value);
  public static void Aware() { SetProcessDpiAwarenessContext(new IntPtr(-4)); }
  readonly string file; readonly bool small; readonly System.Windows.Forms.Timer timer = new System.Windows.Forms.Timer(); int step; Size last;
  public ProbeScreen(string file, bool small) {
    this.file = file; this.small = small; Text = "Multitap probe screen"; FormBorderStyle = FormBorderStyle.None; TopMost = true; KeyPreview = true;
    StartPosition = FormStartPosition.Manual; DoubleBuffered = true; Fit();
    timer.Interval = 16; timer.Tick += (s, e) => { step++; if (step % 3 == 0) Fit(); Invalidate(new Rectangle(0, Height / 2 - Side, Width, Side * 2)); }; timer.Start();
    KeyDown += (s, e) => Write("key", (int)e.KeyCode, true); KeyUp += (s, e) => Write("key", (int)e.KeyCode, false);
    MouseDown += (s, e) => Press(e, true); MouseUp += (s, e) => Press(e, false);
  }
  int Side { get { return Math.Max(16, Height / 18); } }
  void Fit() { var b = Screen.PrimaryScreen.Bounds; var at = small ? new Rectangle(b.X, b.Y, 240, 160) : b; if (Bounds != at) Bounds = at; if (last != b.Size) { last = b.Size; Line("{\"event\":\"size\",\"width\":" + b.Width + ",\"height\":" + b.Height + ",\"screens\":" + Screen.AllScreens.Length + "}"); Invalidate(); } }
  void Write(string what, int code, bool down) { Line("{\"event\":\"" + what + "\",\"code\":" + code + ",\"down\":" + (down ? "true" : "false") + "}"); }
  void Press(MouseEventArgs e, bool down) { Line("{\"event\":\"button\",\"button\":\"" + e.Button + "\",\"x\":" + e.X + ",\"y\":" + e.Y + ",\"down\":" + (down ? "true" : "false") + "}"); }
  void Line(string value) { File.AppendAllText(file, value + "\n"); }
  protected override void OnPaint(PaintEventArgs e) {
    int w = Width, h = Height; var g = e.Graphics;
    g.FillRectangle(Brushes.Red, 0, 0, w / 2, h / 2); g.FillRectangle(Brushes.Lime, w / 2, 0, w - w / 2, h / 2);
    g.FillRectangle(Brushes.Blue, 0, h / 2, w / 2, h - h / 2); g.FillRectangle(Brushes.Yellow, w / 2, h / 2, w - w / 2, h - h / 2);
    g.FillRectangle(Brushes.White, (step * 4) % Math.Max(1, w - Side), h / 2 - Side / 2, Side, Side);
  }
}
'@ -ReferencedAssemblies System.Windows.Forms, System.Drawing
[ProbeScreen]::Aware()
[Windows.Forms.Application]::Run((New-Object ProbeScreen (Join-Path $Out 'screen-events.txt'), ([bool]$Small)))
