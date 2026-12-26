# How long the app takes from a double click to its first screen, and where that time goes: when each of its modules was
# loaded, when its window was made and shown, and the processor time spent until then. Dot-sourced by run.ps1.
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
  [DllImport("winmm.dll")] static extern uint timeBeginPeriod(uint ms);
  public sealed class Seen { public int madeMs = -1, shownMs = -1, processorMs, reads; public long readBytes; public List<string> modules = new List<string>(); }
  [StructLayout(LayoutKind.Sequential)] struct Io { public ulong reads, writes, others, readBytes, writeBytes, otherBytes; }
  [DllImport("kernel32.dll")] static extern bool GetProcessIoCounters(IntPtr process, out Io io);
  public static Seen Run(string program, int limitMs) {
    timeBeginPeriod(1); var seen = new Seen(); var known = new HashSet<IntPtr>(); var modules = new IntPtr[1024]; var name = new StringBuilder(260);
    using (var process = Process.Start(new ProcessStartInfo(program) { UseShellExecute = false, WorkingDirectory = @"C:\" })) {
      var id = (uint)process.Id; var handle = process.Handle; var started = process.StartTime;
      Func<int> now = () => (int)(DateTime.Now - started).TotalMilliseconds;
      while (now() < limitMs && !process.HasExited) {
        int needed; if (EnumProcessModulesEx(handle, modules, modules.Length * IntPtr.Size, out needed, 3)) {
          var at = now(); for (var i = 0; i < Math.Min(needed / IntPtr.Size, modules.Length); i++) if (known.Add(modules[i])) { name.Clear(); GetModuleBaseNameW(handle, modules[i], name, 260); seen.modules.Add(at + " " + name); }
        }
        bool made = false, shown = false;
        EnumWindows((window, value) => { uint of; GetWindowThreadProcessId(window, out of); if (of == id) { name.Clear(); GetClassNameW(window, name, 260); if (name.ToString().StartsWith("FLUTTER_RUNNER")) { made = true; shown |= IsWindowVisible(window); } } return true; }, IntPtr.Zero);
        if (made && seen.madeMs < 0) seen.madeMs = now();
        if (shown) { seen.shownMs = now(); process.Refresh(); seen.processorMs = (int)process.TotalProcessorTime.TotalMilliseconds; Io io; if (GetProcessIoCounters(handle, out io)) { seen.reads = (int)io.reads; seen.readBytes = (long)io.readBytes; } break; }
        System.Threading.Thread.Sleep(2);
      }
    }
    return seen;
  }
}
'@
function End-App { App-Ids | ForEach-Object { foreach ($w in [ProbeView]::Windows($_)) { [void][ProbeView]::PostMessage($w.Key, 0x10, [IntPtr]::Zero, [IntPtr]::Zero) } }; $null = Wait-For 'the app to end' 20 { -not (App-Ids) } }
# Ten starts one after the other, each ended as a person ends it, before anybody has signed in.
function Measure-Starts([int]$times = 10) {
  End-App; $all = foreach ($i in 1..$times) { Start-Sleep 2; $s = [StartWatch]::Run($app, 30000); if ($s.shownMs -lt 0) { throw "start $i showed no window in 30 s" }; Start-Sleep 3; End-App; $s }
  $all | ConvertTo-Json -Depth 4 | Set-Content (Join-Path $Out 'starts.json') -Encoding UTF8; $null = Start-Process $app; $null = Wait-For 'the first screen' 40 { Find-Words $apps 'Server setup needed' }
  $middle = { param($values) @($values | Sort-Object)[[int][Math]::Floor(@($values).Count / 2)] }
  [ordered]@{ first = $all[0].shownMs; middle = & $middle $all.shownMs; most = ($all.shownMs | Measure-Object -Maximum).Maximum; made = & $middle $all.madeMs; processor = & $middle $all.processorMs; readKB = [int]((& $middle $all.readBytes) / 1KB) }
}
