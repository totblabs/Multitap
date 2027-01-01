// How the processes of one program end, and two small things beside it. sizes.mjs uses it, on GitHub's machines only.
//   ends.exe watch <file> <stop file> <program>   a line of JSON for every start and every end of a process of this name, with its exit code, until the stop file is there;
//                                               3 s after a start also whether the heap of the process is checked (verifier.dll is there with full page heap)
//   ends.exe zip <file> <zip>                     packs one file of any size (Compress-Archive stops at 2 GB)
//   ends.exe boom                                 dies of a fault, to see that this Windows writes it down and keeps a dump
// Times ("at") are milliseconds since 1970.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Management;
using System.Runtime.InteropServices;
using System.Threading;

static class Ends {
  [DllImport("kernel32.dll")] static extern IntPtr OpenProcess(uint access, bool inherit, int pid);
  [DllImport("kernel32.dll")] static extern bool GetExitCodeProcess(IntPtr process, out uint code);
  [DllImport("kernel32.dll")] static extern uint WaitForSingleObject(IntPtr process, uint ms);
  [DllImport("kernel32.dll")] static extern bool CloseHandle(IntPtr handle);
  [DllImport("kernel32.dll")] static extern bool ProcessIdToSessionId(int pid, out int session);
  [DllImport("kernel32.dll")] static extern void RtlFillMemory(IntPtr at, IntPtr size, byte value);
  static long Now() { return (long)(DateTime.UtcNow - new DateTime(1970, 1, 1, 0, 0, 0, DateTimeKind.Utc)).TotalMilliseconds; }
  static string Quote(string s) { return "\"" + (s ?? "").Replace("\\", "\\\\").Replace("\"", "\\\"").Replace("\r", " ").Replace("\n", " ") + "\""; }
  static void Row(string file, string row) { for (int n = 0; ; n++) try { File.AppendAllText(file, row + "\n"); return; } catch (IOException) { if (n > 50) throw; Thread.Sleep(5); } }
  static string Command(int pid) { try { using (var q = new ManagementObjectSearcher("SELECT CommandLine FROM Win32_Process WHERE ProcessId=" + pid)) foreach (ManagementObject o in q.Get()) return o["CommandLine"] as string; } catch (Exception e) { return e.Message; } return null; }
  static string Checked(int pid) { try { using (var p = Process.GetProcessById(pid)) { foreach (ProcessModule m in p.Modules) if (string.Equals(m.ModuleName, "verifier.dll", StringComparison.OrdinalIgnoreCase)) return "yes"; return "no"; } } catch (Exception e) { return e.Message; } }
  static int Main(string[] a) {
    if (a.Length == 1 && a[0] == "boom") { RtlFillMemory(new IntPtr(0x7ffe0000), new IntPtr(64), 1); return 0; }
    if (a.Length == 3 && a[0] == "zip") { using (var to = ZipFile.Open(a[2], ZipArchiveMode.Create)) to.CreateEntryFromFile(a[1], Path.GetFileName(a[1]), CompressionLevel.Fastest); return 0; }
    if (a.Length != 4 || a[0] != "watch") { Console.Error.WriteLine("ends.exe watch|zip|boom"); return 2; }
    var open = new Dictionary<int, KeyValuePair<IntPtr, long>>(); var strange = new HashSet<int>(); var asked = new HashSet<int>(); string file = a[1]; try { Process.EnterDebugMode(); } catch (Exception) { }
    while (!File.Exists(a[2])) {
      foreach (var p in Process.GetProcessesByName(a[3])) using (p) {
        if (open.ContainsKey(p.Id) || strange.Contains(p.Id)) continue; int pid = p.Id, session; ProcessIdToSessionId(pid, out session);
        IntPtr h = OpenProcess(0x101000, false, pid); if (h == IntPtr.Zero) { strange.Add(pid); Row(file, "{\"at\":" + Now() + ",\"event\":\"closed to us\",\"pid\":" + pid + "}"); continue; }
        open[pid] = new KeyValuePair<IntPtr, long>(h, Now()); Row(file, "{\"at\":" + Now() + ",\"event\":\"start\",\"pid\":" + pid + ",\"session\":" + session + ",\"command\":" + Quote(Command(pid)) + "}"); }
      foreach (var pid in new List<int>(open.Keys)) { var one = open[pid]; if (Now() - one.Value > 3000 && asked.Add(pid)) Row(file, "{\"at\":" + Now() + ",\"event\":\"checked\",\"pid\":" + pid + ",\"heap\":" + Quote(Checked(pid)) + "}"); if (WaitForSingleObject(one.Key, 0) != 0) continue; uint code; GetExitCodeProcess(one.Key, out code);
        Row(file, "{\"at\":" + Now() + ",\"event\":\"end\",\"pid\":" + pid + ",\"code\":\"0x" + code.ToString("X8") + "\",\"livedMs\":" + (Now() - one.Value) + "}"); CloseHandle(one.Key); open.Remove(pid); asked.Remove(pid); }
      Thread.Sleep(40);
    }
    return 0;
  }
}
