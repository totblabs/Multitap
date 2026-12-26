# Where the processor time of a start goes: which threads run, and in which module, sampled from outside every few milliseconds.
Add-Type @'
using System; using System.Collections.Generic; using System.Diagnostics; using System.Linq; using System.Runtime.InteropServices; using System.Text;
public static class StartSamples {
  [DllImport("kernel32.dll")] static extern IntPtr OpenThread(uint access, bool inherit, uint id);
  [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr h);
  [DllImport("kernel32.dll")] static extern uint SuspendThread(IntPtr h);
  [DllImport("kernel32.dll")] static extern uint ResumeThread(IntPtr h);
  [DllImport("kernel32.dll")] static extern bool GetThreadContext(IntPtr h, IntPtr context);
  [DllImport("kernel32.dll")] static extern bool GetThreadTimes(IntPtr h, out long made, out long ended, out long kernel, out long user);
  [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] static extern int GetThreadDescription(IntPtr h, out IntPtr name);
  [DllImport("kernel32.dll")] static extern IntPtr LocalFree(IntPtr p);
  [DllImport("kernel32.dll")] static extern bool ReadProcessMemory(IntPtr process, IntPtr at, byte[] to, IntPtr size, out IntPtr read);
  [DllImport("kernel32.dll")] static extern IntPtr VirtualQueryEx(IntPtr process, IntPtr at, out Region region, IntPtr size);
  [StructLayout(LayoutKind.Sequential)] struct Region { public IntPtr at, allocation; public uint protection; public ushort partition; public IntPtr size; public uint state, protect, type; }
  [DllImport("psapi.dll")] static extern bool EnumProcessModulesEx(IntPtr process, [Out] IntPtr[] modules, int bytes, out int needed, uint filter);
  [DllImport("psapi.dll", CharSet = CharSet.Unicode)] static extern uint GetModuleBaseNameW(IntPtr process, IntPtr module, StringBuilder name, int size);
  [StructLayout(LayoutKind.Sequential)] struct Info { public IntPtr at; public uint size; public IntPtr entry; }
  [DllImport("psapi.dll")] static extern bool GetModuleInformation(IntPtr process, IntPtr module, out Info info, int size);
  delegate bool Each(IntPtr window, IntPtr value);
  [DllImport("user32.dll")] static extern bool EnumWindows(Each each, IntPtr value);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr window, out uint process);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr window);
  [DllImport("winmm.dll")] static extern uint timeBeginPeriod(uint ms);
  sealed class T { public IntPtr h; public string name = ""; public long cpu; public int id; }
  public static string Run(string program, int limitMs) {
    timeBeginPeriod(1); var raw = Marshal.AllocHGlobal(1232 + 16); var context = (IntPtr)(((long)raw + 15) & ~15L);
    var threads = new Dictionary<int, T>(); var where = new Dictionary<string, int>(); var line = new StringBuilder(); var output = new StringBuilder(); var modules = new List<Tuple<long, long, string>>(); var known = new HashSet<IntPtr>(); var list = new IntPtr[1024]; var name = new StringBuilder(260); var stack = new byte[4096];
    using (var process = Process.Start(new ProcessStartInfo(program) { UseShellExecute = false, WorkingDirectory = @"C:\" })) {
      var id = (uint)process.Id; var handle = process.Handle; var started = process.StartTime; Func<int> now = () => (int)(DateTime.Now - started).TotalMilliseconds;
      Func<long, string> of = rip => { foreach (var m in modules) if (rip >= m.Item1 && rip < m.Item2) return m.Item3 + "+" + ((rip - m.Item1) >> 12 << 12).ToString("x"); Region r; if (VirtualQueryEx(handle, (IntPtr)rip, out r, (IntPtr)Marshal.SizeOf(typeof(Region))) != IntPtr.Zero) return "code" + (r.type == 0x40000 ? "-mapped" : "") + ":" + r.allocation.ToString("x"); return "?"; };
      int slice = 0; var before = new Dictionary<int, long>(); bool shown = false; int samples = 0; var top = new Dictionary<string, int>();
      while (now() < limitMs && !process.HasExited && !shown) {
        int needed; if (EnumProcessModulesEx(handle, list, list.Length * IntPtr.Size, out needed, 3)) for (var i = 0; i < Math.Min(needed / IntPtr.Size, list.Length); i++) if (known.Add(list[i])) { Info info; name.Clear(); GetModuleBaseNameW(handle, list[i], name, 260); if (GetModuleInformation(handle, list[i], out info, Marshal.SizeOf(typeof(Info)))) modules.Add(Tuple.Create((long)info.at, (long)info.at + info.size, name.ToString())); }
        if (samples++ % 8 == 0) { process.Refresh(); foreach (ProcessThread t in process.Threads) if (!threads.ContainsKey(t.Id)) { var h = OpenThread(0x0002 | 0x0008 | 0x0040 | 0x0800, false, (uint)t.Id); if (h != IntPtr.Zero) threads[t.Id] = new T { h = h, id = t.Id }; } }
        foreach (var t in threads.Values) {
          long a, b, k, u; if (!GetThreadTimes(t.h, out a, out b, out k, out u)) continue; var cpu = k + u; 
          if (SuspendThread(t.h) == uint.MaxValue) continue; Marshal.WriteInt32(context, 0x30, 0x100001); var got = GetThreadContext(t.h, context); var rip = got ? Marshal.ReadInt64(context, 0xF8) : 0; var rsp = got ? Marshal.ReadInt64(context, 0x98) : 0;
          IntPtr read; var stacked = got && ReadProcessMemory(handle, (IntPtr)rsp, stack, (IntPtr)stack.Length, out read) ; ResumeThread(t.h); if (!got) continue;
          var place = of(rip); if (place.StartsWith("ntdll") || place.StartsWith("win32u")) { var code = stack; if (t.cpu == cpu) continue; }
          t.cpu = cpu; if (t.name == "") { IntPtr p; if (GetThreadDescription(t.h, out p) >= 0) { t.name = Marshal.PtrToStringUni(p); LocalFree(p); } }
          // The nearest module of a caller, when the place itself is generated code or the system.
          var caller = ""; if (stacked) for (var o = 0; o + 8 <= stack.Length; o += 8) { var v = BitConverter.ToInt64(stack, o); foreach (var m in modules) if (v > m.Item1 && v < m.Item2 && (m.Item3.StartsWith("flutter") || m.Item3.StartsWith("d3d") || m.Item3.StartsWith("Multitap") || m.Item3.StartsWith("dwrite"))) { caller = m.Item3 + "+" + ((v - m.Item1) >> 12 << 12).ToString("x"); break; } if (caller != "") break; }
          var key = t.id + " " + t.name + " | " + place + " < " + caller; int n; where.TryGetValue(key, out n); where[key] = n + 1;
        }
        if (now() / 100 != slice) { slice = now() / 100; line.Clear(); foreach (var t in threads.Values) { long a, b, k, u; if (!GetThreadTimes(t.h, out a, out b, out k, out u)) continue; long was; before.TryGetValue(t.id, out was); if (k + u - was > 50000) line.Append(" " + t.id + "(" + t.name + ")=" + (k + u - was) / 10000); before[t.id] = k + u; } output.AppendLine("t" + slice * 100 + line); }
        EnumWindows((window, value) => { uint p; GetWindowThreadProcessId(window, out p); if (p == id && IsWindowVisible(window)) { name.Clear(); shown = true; } return true; }, IntPtr.Zero);
        System.Threading.Thread.Sleep(2);
      }
      output.AppendLine("shown " + now() + " samples " + samples);
      foreach (var t in threads.Values) { long a, b, k, u; if (GetThreadTimes(t.h, out a, out b, out k, out u) && k + u > 100000) output.AppendLine("thread " + t.id + " " + t.name + " cpu " + (k + u) / 10000 + " kernel " + k / 10000 + " from " + (DateTime.FromFileTime(a) - started).TotalMilliseconds.ToString("0")); CloseHandle(t.h); }
      foreach (var w in where.OrderByDescending(x => x.Value).Take(150)) output.AppendLine(w.Value + "  " + w.Key);
    }
    Marshal.FreeHGlobal(raw); return output.ToString();
  }
}
'@
function Sample-Starts { foreach ($i in 1..3) { End-App; Start-Sleep 2; [StartSamples]::Run($app, 30000) | Set-Content (Join-Path $Out "samples-$i.txt") -Encoding UTF8; Start-Sleep 3 }; 'three' }
