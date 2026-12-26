# How long the app takes from a double click to its window and to its first screen, and where that time goes: when each of
# its modules was loaded, when its window was made and shown, when the picture it opens with gave way to the app, the longest
# time that window did not answer (Windows calls one "not responding" after five seconds), and the processor time spent
# until then. Dot-sourced by run.ps1.
Add-Type @'
using System; using System.Collections.Generic; using System.Diagnostics; using System.Runtime.InteropServices; using System.Text;
public static class StartWatch {
  [DllImport("psapi.dll", SetLastError = true)] static extern bool EnumProcessModulesEx(IntPtr process, [Out] IntPtr[] modules, int bytes, out int needed, uint filter);
  [DllImport("psapi.dll", CharSet = CharSet.Unicode)] static extern uint GetModuleBaseNameW(IntPtr process, IntPtr module, StringBuilder name, int size);
  delegate bool Each(IntPtr window, IntPtr value);
  [DllImport("user32.dll")] static extern bool EnumWindows(Each each, IntPtr value);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr window, out uint process);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr window);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassNameW(IntPtr window, StringBuilder name, int size);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern IntPtr FindWindowExW(IntPtr parent, IntPtr after, string type, string name);
  [DllImport("user32.dll")] static extern IntPtr SendMessageTimeoutW(IntPtr window, uint message, IntPtr w, IntPtr l, uint flags, uint ms, out IntPtr result);
  [DllImport("winmm.dll")] static extern uint timeBeginPeriod(uint ms);
  public sealed class Seen { public int madeMs = -1, shownMs = -1, contentMs = -1, silentMs, processorMs, reads; public long readBytes; public List<string> modules = new List<string>(); }
  [StructLayout(LayoutKind.Sequential)] struct Io { public ulong reads, writes, others, readBytes, writeBytes, otherBytes; }
  [DllImport("kernel32.dll")] static extern bool GetProcessIoCounters(IntPtr process, out Io io);
  public static Seen Run(string program, int limitMs) {
    var asked = IntPtr.Zero; var over = false; System.Threading.Thread asking = null;
    timeBeginPeriod(1); var seen = new Seen(); var known = new HashSet<IntPtr>(); var modules = new IntPtr[1024]; var name = new StringBuilder(260);
    using (var process = Process.Start(new ProcessStartInfo(program) { UseShellExecute = false, WorkingDirectory = @"C:\" })) {
      var id = (uint)process.Id; var handle = process.Handle; var started = process.StartTime;
      Func<int> now = () => (int)(DateTime.Now - started).TotalMilliseconds;
      while (now() < limitMs && !process.HasExited) {
        int needed; if (EnumProcessModulesEx(handle, modules, modules.Length * IntPtr.Size, out needed, 3)) {
          var at = now(); for (var i = 0; i < Math.Min(needed / IntPtr.Size, modules.Length); i++) if (known.Add(modules[i])) { name.Clear(); GetModuleBaseNameW(handle, modules[i], name, 260); seen.modules.Add(at + " " + name); }
        }
        bool made = false, shown = false, opening = false;
        EnumWindows((window, value) => { uint of; GetWindowThreadProcessId(window, out of); if (of == id) { name.Clear(); GetClassNameW(window, name, 260); if (name.ToString() == "MULTITAP_CLIENT_WINDOW") { made = true; asked = window; shown |= IsWindowVisible(window); opening |= FindWindowExW(window, IntPtr.Zero, "MULTITAP_OPENING_PICTURE", null) != IntPtr.Zero; } } return true; }, IntPtr.Zero);
        if (made && seen.madeMs < 0) seen.madeMs = now();
        if (shown && seen.shownMs < 0) {
          seen.shownMs = now(); var window = asked;
          asking = new System.Threading.Thread(() => { while (!System.Threading.Volatile.Read(ref over)) { var clock = Stopwatch.StartNew(); IntPtr answer; SendMessageTimeoutW(window, 0, IntPtr.Zero, IntPtr.Zero, 0, 20000, out answer); seen.silentMs = Math.Max(seen.silentMs, (int)clock.ElapsedMilliseconds); System.Threading.Thread.Sleep(5); } }); asking.Start();
        }
        if (shown && !opening) { seen.contentMs = now(); process.Refresh(); seen.processorMs = (int)process.TotalProcessorTime.TotalMilliseconds; Io io; if (GetProcessIoCounters(handle, out io)) { seen.reads = (int)io.reads; seen.readBytes = (long)io.readBytes; } break; }
        System.Threading.Thread.Sleep(2);
      }
      if (asking != null) { System.Threading.Thread.Sleep(1000); System.Threading.Volatile.Write(ref over, true); asking.Join(); }
    }
    return seen;
  }
}
'@
function End-App { App-Ids | ForEach-Object { foreach ($w in [ProbeView]::Windows($_)) { [void][ProbeView]::PostMessage($w.Key, 0x10, [IntPtr]::Zero, [IntPtr]::Zero) } }; $null = Wait-For 'the app to end' 20 { -not (App-Ids) } }
# What is on the screen while the app opens, every tenth of a second (start-<ms>.png), and when the picture behind the first
# screen had come: the first look from which the right side of the window is what it is at the end.
function Look-AtStart([int]$ms = 3500, [switch]$Keep) {
  End-App; Start-Sleep 2; $area = [Windows.Forms.Screen]::PrimaryScreen.Bounds; $shots = @(); $at = [Diagnostics.Stopwatch]::StartNew(); $null = Start-Process $app
  while ($at.ElapsedMilliseconds -lt $ms) {
    $b = New-Object Drawing.Bitmap $area.Width, $area.Height; $g = [Drawing.Graphics]::FromImage($b); $when = $at.ElapsedMilliseconds; $g.CopyFromScreen($area.X, $area.Y, 0, 0, $b.Size); $g.Dispose()
    $shots += , @($when, $b); Start-Sleep -Milliseconds ([Math]::Max(1, 100 - ($at.ElapsedMilliseconds - $when)))
  }
  $window = App-Ids | ForEach-Object { [ProbeView]::Windows($_) } | Select-Object -First 1; $x, $y, $w, $h = [int[]]([ProbeView]::Frame($window.Key) -split '[, x]'); $last = $shots[-1][1]; $since = -1
  foreach ($s in $shots) {
    $same = $true; foreach ($i in 0..7) { foreach ($j in 0..5) { $a = $s[1].GetPixel($x + $w * (74 + 3 * $i) / 100, $y + $h * (30 + 10 * $j) / 100); $z = $last.GetPixel($x + $w * (74 + 3 * $i) / 100, $y + $h * (30 + 10 * $j) / 100)
      if ([Math]::Abs($a.R - $z.R) + [Math]::Abs($a.G - $z.G) + [Math]::Abs($a.B - $z.B) -gt 12) { $same = $false } } }
    if (-not $same) { $since = -1 } elseif ($since -lt 0) { $since = $s[0] }
  }
  foreach ($s in $shots) { if ($Keep) { $s[1].Save((Join-Path $Out ('start-{0:d4}.png' -f [int]$s[0])), [Drawing.Imaging.ImageFormat]::Png) }; $s[1].Dispose() }
  [int]$since
}
# Ten starts one after the other, each ended as a person ends it, before anybody has signed in.
function Measure-Starts([int]$times = 10) {
  $scene = @((Look-AtStart -Keep), (Look-AtStart), (Look-AtStart)); End-App; $all = foreach ($i in 1..$times) { Start-Sleep 2; $s = [StartWatch]::Run($app, 30000); if ($s.contentMs -lt 0) { throw "start $i showed no first screen in 30 s" }; Start-Sleep 3; End-App; $s }
  $all | ConvertTo-Json -Depth 4 | Set-Content (Join-Path $Out 'starts.json') -Encoding UTF8; $null = Start-Process $app; $null = Wait-For 'the first screen' 40 { Find-Words $apps 'Server setup needed' }
  $middle = { param($values) @($values | Sort-Object)[[int][Math]::Floor(@($values).Count / 2)] }
  [ordered]@{ window = & $middle $all.shownMs; windowMost = ($all.shownMs | Measure-Object -Maximum).Maximum; first = $all[0].contentMs; middle = & $middle $all.contentMs; most = ($all.contentMs | Measure-Object -Maximum).Maximum; silent = & $middle $all.silentMs; silentMost = ($all.silentMs | Measure-Object -Maximum).Maximum; scene = & $middle $scene; sceneMost = ($scene | Measure-Object -Maximum).Maximum; made = & $middle $all.madeMs; processor = & $middle $all.processorMs; readKB = [int]((& $middle $all.readBytes) / 1KB) }
}
