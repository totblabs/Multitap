# layout.ps1 <how> [limit in ms]: makes Windows lay its displays out anew, as it does by itself when a monitor wakes or when
# two sizes come right after another, and writes down what becomes of it, one JSON line each: `before`, `set` (Windows'
# answer), `displays` for every layout after it, `end`. `before` also names the adapter each display is on (`adapters`, Windows' device id). The end is three seconds after the first layout came back, or the limit.
# how: extend, clone, internal, external (the layouts Windows keeps by itself), or read: only the present one, changing
# nothing. Everything but read only on a throwaway machine.
param([ValidateSet('read', 'extend', 'clone', 'internal', 'external')][string]$How = 'read', [int]$LimitMs = 20000)
$ErrorActionPreference = 'Stop'
if ($How -ne 'read' -and -not $env:GITHUB_ACTIONS) { throw 'Only on a throwaway machine' }
Add-Type @'
using System; using System.Diagnostics; using System.Runtime.InteropServices; using System.Text; using System.Threading;
public static class ProbeLayout {
  [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct Device { public int Size; [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string Name; [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] public string Text; public int State; [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] public string Id; [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 128)] public string Key; }
  [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct Mode { [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string Name; public short Spec, Driver, Size, Extra; public int Fields, X, Y, Orientation, Fixed; public short Color, Duplex, YRes, TrueType, Collate; [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 32)] public string Form; public short LogPixels; public int Bits, Width, Height, Flags, Frequency, A, B, C, D, E, F, PanX, PanY; }
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern bool EnumDisplayDevicesW(string device, int index, ref Device value, int flags);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern bool EnumDisplaySettingsW(string device, int mode, ref Mode value);
  [DllImport("user32.dll")] static extern int SetDisplayConfig(uint paths, IntPtr path, uint modes, IntPtr mode, uint flags);
  [DllImport("user32.dll")] static extern bool SetProcessDpiAwarenessContext(IntPtr value);
  static string adapters;
  static string Now() {
    var text = new StringBuilder("["); var ids = new StringBuilder("[");
    for (int i = 0; ; i++) {
      var d = new Device(); d.Size = Marshal.SizeOf(typeof(Device)); if (!EnumDisplayDevicesW(null, i, ref d, 0)) break; if ((d.State & 1) == 0) continue;
      var m = new Mode(); m.Size = (short)Marshal.SizeOf(typeof(Mode)); if (!EnumDisplaySettingsW(d.Name, -1, ref m)) continue;
      if (text.Length > 1) text.Append(','); text.AppendFormat("\"{0} {1}x{2} at {3},{4}{5}\"", d.Name.TrimStart('\\', '.'), m.Width, m.Height, m.X, m.Y, (d.State & 4) != 0 ? " first" : "");
      if (ids.Length > 1) ids.Append(','); ids.Append('"').Append(d.Id.Replace("\\", "\\\\").Replace("\"", "")).Append('"');
    }
    adapters = ids.Append(']').ToString(); return text.Append(']').ToString();
  }
  static void Line(string value) { Console.Out.WriteLine(value); Console.Out.Flush(); }
  static void Say(string what, long at, string displays) { Line("{\"event\":\"" + what + "\",\"at\":" + at + ",\"displays\":" + displays + "}"); }
  public static void Run(string how, int limit) {
    SetProcessDpiAwarenessContext(new IntPtr(-4)); string before = Now(), last = before; Line("{\"event\":\"before\",\"at\":0,\"displays\":" + before + ",\"adapters\":" + adapters + "}"); if (how == "read") return;
    uint flags = 0x80u | (how == "internal" ? 1u : how == "clone" ? 2u : how == "extend" ? 4u : 8u);
    int code = -1; long took = -1, back = -1; bool changed = false, told = false; var clock = Stopwatch.StartNew();
    // Asked on a thread of its own: the layouts that come while Windows is still at it are written down too.
    var set = new Thread(() => { code = SetDisplayConfig(0, IntPtr.Zero, 0, IntPtr.Zero, flags); Interlocked.Exchange(ref took, clock.ElapsedMilliseconds); }); set.IsBackground = true; set.Start();
    for (;;) {
      if (!told && Interlocked.Read(ref took) >= 0) { told = true; Line("{\"event\":\"set\",\"ms\":" + took + ",\"code\":" + code + "}"); }
      string now = Now(); long at = clock.ElapsedMilliseconds;
      if (now != last) { last = now; changed = true; back = now == before ? at : -1; Say("displays", at, now); }
      if (at > limit || told && (changed ? back >= 0 && at - back > 3000 : at - took > 5000)) break;
      Thread.Sleep(5);
    }
    Line("{\"event\":\"end\",\"changed\":" + (changed ? "true" : "false") + ",\"backMs\":" + (back >= 0 ? back.ToString() : "null") + "}");
  }
}
'@
[ProbeLayout]::Run($How, $LimitMs)
