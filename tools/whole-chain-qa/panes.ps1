# A plain Windows program with two panes and the line between them, for a finger that drags the line or the border of the window.
#   panes.ps1 -Out <file>      a line of JSON, written anew whenever something changed, in the screen's own pixels:
#   {"line":<left edge of the line>,"top":..,"bottom":..,"window":[left,top,right,bottom],"presses":<how many>,"pressed":[x,y,<1 a finger, 0 a mouse>]}
param([Parameter(Mandatory)][string]$Out)
$ErrorActionPreference = 'Stop'
Add-Type -ReferencedAssemblies System.Windows.Forms, System.Drawing -TypeDefinition @'
using System; using System.Drawing; using System.IO; using System.Runtime.InteropServices; using System.Windows.Forms; using Timer = System.Windows.Forms.Timer;
public class Panes : Form {
  [StructLayout(LayoutKind.Sequential)] struct Box { public int left, top, right, bottom; }
  [DllImport("user32.dll")] static extern IntPtr GetMessageExtraInfo();
  [DllImport("user32.dll")] static extern IntPtr SetThreadDpiAwarenessContext(IntPtr context);
  [DllImport("dwmapi.dll")] static extern int DwmGetWindowAttribute(IntPtr window, int what, out Box box, int size);
  readonly SplitContainer split = new SplitContainer(); readonly ListBox list = new ListBox(); readonly Panel page = new Panel(); readonly string path; string last = "", pressed = "null"; int presses;
  Panes(string path) {
    this.path = path; Text = "Panes"; StartPosition = FormStartPosition.Manual; AutoScaleMode = AutoScaleMode.None; Bounds = new Rectangle(170, 50, 640, 340); TopMost = true;
    split.Dock = DockStyle.Fill; split.BackColor = Color.Silver; split.SplitterWidth = 4; list.Dock = DockStyle.Fill; list.BorderStyle = BorderStyle.None; list.IntegralHeight = false; for (int n = 0; n < 60; n++) list.Items.Add("row " + n);
    page.Dock = DockStyle.Fill; page.BackColor = Color.White; page.MouseDown += delegate { Point at = Cursor.Position; presses++; pressed = "[" + at.X + "," + at.Y + "," + ((GetMessageExtraInfo().ToInt64() & 0xFFFFFF00) == 0xFF515700 ? 1 : 0) + "]"; };
    split.Panel1.Controls.Add(list); split.Panel2.Controls.Add(page); Controls.Add(split); Load += delegate { split.SplitterDistance = 200; Activate(); };
    Timer timer = new Timer(); timer.Interval = 40; timer.Tick += delegate { Tell(); }; timer.Start();
  }
  void Tell() {
    Box box; DwmGetWindowAttribute(Handle, 9, out box, 16); Rectangle line = split.RectangleToScreen(split.SplitterRectangle);
    string now = "{\"line\":" + line.Left + ",\"top\":" + line.Top + ",\"bottom\":" + line.Bottom + ",\"window\":[" + box.left + "," + box.top + "," + box.right + "," + box.bottom + "],\"presses\":" + presses + ",\"pressed\":" + pressed + "}";
    if (now != last) try { File.WriteAllText(path, now); last = now; } catch (IOException) { }
  }
  [STAThread] public static void Show(string path) { SetThreadDpiAwarenessContext(new IntPtr(-4)); Application.EnableVisualStyles(); Application.Run(new Panes(path)); }
}
'@
[Panes]::Show($Out)
