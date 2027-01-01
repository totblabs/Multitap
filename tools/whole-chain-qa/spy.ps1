# What Windows itself gets of the keyboard and the mouse, whoever is in front: a line for each report (raw input), with the time.
#   spy.ps1 -Out <file>      <ms since 1970> m <flags> <buttons> <wheel> <dx> <dy>      or      <ms> k <virtual key> <1 down, 0 up>
#   and <ms> f <program> when another program comes to the front
# Turns "Enhance pointer precision" off first: a game that reads the cursor's way (Luanti) would else turn farther for a fast hand than for a slow one.
param([Parameter(Mandatory)][string]$Out)
$ErrorActionPreference = 'Stop'
Add-Type -ReferencedAssemblies System.Windows.Forms -TypeDefinition @'
using System; using System.IO; using System.Runtime.InteropServices; using System.Windows.Forms; using Timer = System.Windows.Forms.Timer;
public class Spy : NativeWindow {
  [StructLayout(LayoutKind.Sequential)] struct Device { public ushort page, usage; public uint flags; public IntPtr target; }
  [DllImport("user32.dll", SetLastError = true)] static extern bool RegisterRawInputDevices(Device[] devices, uint count, uint size);
  [DllImport("user32.dll")] static extern uint GetRawInputData(IntPtr input, uint command, byte[] data, ref uint size, uint header);
  [DllImport("user32.dll")] static extern bool SystemParametersInfo(uint action, uint value, int[] data, uint flags);
  static readonly DateTime Epoch = new DateTime(1970, 1, 1, 0, 0, 0, DateTimeKind.Utc); readonly StreamWriter file; readonly byte[] data = new byte[256];
  public Spy(string path) {
    file = new StreamWriter(path) { AutoFlush = true }; SystemParametersInfo(4, 0, new int[] { 0, 0, 0 }, 0); CreateHandle(new CreateParams());
    var devices = new[] { new Device { page = 1, usage = 2, flags = 0x100, target = Handle }, new Device { page = 1, usage = 6, flags = 0x100, target = Handle } };
    if (!RegisterRawInputDevices(devices, 2, (uint)Marshal.SizeOf(typeof(Device)))) throw new Exception("raw input " + Marshal.GetLastWin32Error()); Line("ready");
    var timer = new Timer { Interval = 250 }; timer.Tick += Front; timer.Start();
  }
  int front; [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow(); [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr window, out int process);
  void Front(object sender, EventArgs e) { int id; GetWindowThreadProcessId(GetForegroundWindow(), out id); if (id == front) return; front = id; string name; try { name = System.Diagnostics.Process.GetProcessById(id).ProcessName; } catch { name = "?"; } Line("f " + name); }
  void Line(string words) { file.WriteLine((long)(DateTime.UtcNow - Epoch).TotalMilliseconds + " " + words); }
  protected override void WndProc(ref Message m) {
    if (m.Msg == 0xFF) { uint size = (uint)data.Length; if (GetRawInputData(m.LParam, 0x10000003, data, ref size, 24) != uint.MaxValue) {
      if (BitConverter.ToUInt32(data, 0) == 0) Line("m " + BitConverter.ToUInt16(data, 24) + " " + BitConverter.ToUInt16(data, 28) + " " + BitConverter.ToInt16(data, 30) + " " + BitConverter.ToInt32(data, 36) + " " + BitConverter.ToInt32(data, 40));
      else if (BitConverter.ToUInt32(data, 0) == 1) Line("k " + BitConverter.ToUInt16(data, 30) + " " + ((BitConverter.ToUInt16(data, 26) & 1) == 0 ? 1 : 0)); } }
    base.WndProc(ref m);
  }
}
'@
(Get-Process -Id $PID).PriorityClass = 'AboveNormal'; $spy = New-Object Spy($Out); [Windows.Forms.Application]::Run()
