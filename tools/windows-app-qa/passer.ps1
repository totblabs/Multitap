# A window of another program that comes to the front and goes again, as a message, a small tool or a capture tool does (behind.ps1).
# -How: close (a window that closes), exit (its program ends), hide, minimise, dialog (a message box), tool (a small topmost one),
# overlay (one over the whole screen), snip (a window hides, and a moment later one over the whole screen comes, as capture tools do),
# clicked (one that comes without the keyboard and closes when it is clicked). -X, -Y: where. Ends when its window is gone.
param([Parameter(Mandatory)][string]$How, [int]$X = 900, [int]$Y = 60, [int]$Milliseconds = 700)
Add-Type -ReferencedAssemblies System.Windows.Forms, System.Drawing -TypeDefinition @'
using System; using System.Drawing; using System.Runtime.InteropServices; using System.Windows.Forms;
public class Passer : Form {
  [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr window);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindow(string kind, string title);
  [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr window, uint message, IntPtr w, IntPtr l);
  readonly bool quiet;
  public Passer(bool quiet, bool top, int x, int y, int w, int h) { this.quiet = quiet; Text = "Passer"; TopMost = top; StartPosition = FormStartPosition.Manual; Bounds = new Rectangle(x, y, w, h); if (quiet || top) { FormBorderStyle = FormBorderStyle.FixedToolWindow; ShowInTaskbar = false; } }
  protected override bool ShowWithoutActivation { get { return quiet; } }
}
'@
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
$screen = [Windows.Forms.Screen]::PrimaryScreen.Bounds
function Pause-For([int]$ms) { $watch = [Diagnostics.Stopwatch]::StartNew(); while ($watch.ElapsedMilliseconds -lt $ms) { [Windows.Forms.Application]::DoEvents(); Start-Sleep -Milliseconds 5 } }
function Show-Front($form) { $form.Show(); [void][Passer]::SetForegroundWindow($form.Handle) }
switch ($How) {
  'close' { $f = New-Object Passer $false, $false, $X, $Y, 360, 200; Show-Front $f; Pause-For $Milliseconds; $f.Close(); Pause-For 1500 }
  'exit' { $f = New-Object Passer $false, $false, $X, $Y, 360, 200; Show-Front $f; Pause-For $Milliseconds; [Diagnostics.Process]::GetCurrentProcess().Kill() }
  'hide' { $f = New-Object Passer $false, $false, $X, $Y, 360, 200; Show-Front $f; Pause-For $Milliseconds; $f.Hide(); Pause-For 1500; $f.Close() }
  'minimise' { $f = New-Object Passer $false, $false, $X, $Y, 360, 200; Show-Front $f; Pause-For $Milliseconds; $f.WindowState = 'Minimized'; Pause-For 1500; $f.Close() }
  'dialog' { $t = New-Object Windows.Forms.Timer; $t.Interval = 60; $script:seen = 0
    $t.add_Tick({ $box = [Passer]::FindWindow('#32770', 'Passer box'); if ($script:seen) { $t.Stop(); [void][Passer]::PostMessage($box, 0x10, [IntPtr]::Zero, [IntPtr]::Zero) } elseif ($box -ne [IntPtr]::Zero) { $script:seen = 1; [void][Passer]::SetForegroundWindow($box); $t.Interval = $Milliseconds } }); $t.Start()
    [void][Windows.Forms.MessageBox]::Show('A message of another program', 'Passer box'); Pause-For 1500 }
  'tool' { $f = New-Object Passer $false, $true, $X, $Y, 260, 120; Show-Front $f; Pause-For $Milliseconds; $f.Close(); Pause-For 1500 }
  'overlay' { $f = New-Object Passer $false, $true, $screen.X, $screen.Y, $screen.Width, $screen.Height; $f.Opacity = 0.3; Show-Front $f; Pause-For $Milliseconds; $f.Close(); Pause-For 1500 }
  'snip' { $f = New-Object Passer $false, $false, $X, $Y, 360, 200; Show-Front $f; Pause-For $Milliseconds; $f.Hide(); Pause-For 170
    $o = New-Object Passer $false, $true, $screen.X, $screen.Y, $screen.Width, $screen.Height; $o.Opacity = 0.3; Show-Front $o; Pause-For $Milliseconds; $o.Close(); Pause-For 1500; $f.Close() }
  'clicked' { $f = New-Object Passer $true, $true, $X, $Y, 260, 120; $f.add_MouseDown({ $f.Tag = 'yes' }); $f.Show(); $watch = [Diagnostics.Stopwatch]::StartNew(); while (-not $f.Tag -and $watch.ElapsedMilliseconds -lt 8000) { Pause-For 20 }; Pause-For 120; $f.Close(); Pause-For 1500 }
  default { throw "no such way: $How" }
}
