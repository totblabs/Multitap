# Windows on this desktop that do not answer. Changing the displays waits for them, so a start that takes ten seconds
# has its reason here: <Out>\waiting.jsonl, one line when a window's thread stops answering and one when it is back.
param([Parameter(Mandatory)][string]$Out)
Add-Type @'
using System; using System.Collections.Generic; using System.Diagnostics; using System.IO; using System.Runtime.InteropServices; using System.Text; using System.Threading;
public static class ProbeWaiting {
  delegate bool Each(IntPtr window, IntPtr value);
  [DllImport("user32.dll")] static extern bool EnumWindows(Each each, IntPtr value);
  [DllImport("user32.dll")] static extern IntPtr FindWindowExW(IntPtr parent, IntPtr after, IntPtr name, IntPtr title);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr window, out uint process);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassNameW(IntPtr window, StringBuilder text, int size);
  [DllImport("user32.dll", SetLastError = true)] static extern IntPtr SendMessageTimeoutW(IntPtr window, uint message, IntPtr w, IntPtr l, uint flags, uint wait, out IntPtr result);
  static string Text(string value) { var b = new StringBuilder(); foreach (char c in value) b.Append(c < 32 || c == '"' || c == '\\' ? '_' : c); return b.ToString(); }
  static void Line(string file, string value) { File.AppendAllText(file, "{\"time\":\"" + DateTime.UtcNow.ToString("yyyy-MM-ddTHH:mm:ss.fffZ") + "\"," + value + "}\n"); }
  public static void Watch(string file) {
    var silent = new Dictionary<uint, long>(); var clock = Stopwatch.StartNew();
    while (true) {
      var first = new Dictionary<uint, IntPtr>(); uint process;
      EnumWindows((w, v) => { uint p; uint t = GetWindowThreadProcessId(w, out p); if (t != 0 && !first.ContainsKey(t)) first[t] = w; return true; }, IntPtr.Zero);
      // Windows that only take messages are told nothing of a display change, but their thread may hold others up.
      for (IntPtr w = FindWindowExW(new IntPtr(-3), IntPtr.Zero, IntPtr.Zero, IntPtr.Zero); w != IntPtr.Zero; w = FindWindowExW(new IntPtr(-3), w, IntPtr.Zero, IntPtr.Zero)) { uint t = GetWindowThreadProcessId(w, out process); if (t != 0 && !first.ContainsKey(t)) first[t] = w; }
      foreach (var one in first) {
        long since; bool was = silent.TryGetValue(one.Key, out since);
        // A thread known to be silent costs no more time: 2 = give up at once on one that Windows calls hung.
        IntPtr result; bool answered = SendMessageTimeoutW(one.Value, 0, IntPtr.Zero, IntPtr.Zero, was ? 2u : 0u, was ? 5u : 120u, out result) != IntPtr.Zero || (!was && Marshal.GetLastWin32Error() != 1460);
        if (answered == !was) continue;
        uint id; GetWindowThreadProcessId(one.Value, out id); var name = new StringBuilder(200); GetClassNameW(one.Value, name, 200); string program = ""; string state = "";
        try { var p = Process.GetProcessById((int)id); program = p.ProcessName; foreach (ProcessThread t in p.Threads) if (t.Id == one.Key) state = t.ThreadState == System.Diagnostics.ThreadState.Wait ? t.WaitReason.ToString() : t.ThreadState.ToString(); } catch { }
        if (!answered) { silent[one.Key] = clock.ElapsedMilliseconds; Line(file, "\"silent\":true,\"pid\":" + id + ",\"thread\":" + one.Key + ",\"program\":\"" + Text(program) + "\",\"class\":\"" + Text(name.ToString()) + "\",\"state\":\"" + state + "\""); }
        else { silent.Remove(one.Key); Line(file, "\"silent\":false,\"pid\":" + id + ",\"thread\":" + one.Key + ",\"program\":\"" + Text(program) + "\",\"ms\":" + (clock.ElapsedMilliseconds - since)); }
      }
      foreach (uint gone in new List<uint>(silent.Keys)) if (!first.ContainsKey(gone)) { Line(file, "\"gone\":true,\"thread\":" + gone + ",\"ms\":" + (clock.ElapsedMilliseconds - silent[gone])); silent.Remove(gone); }
      Thread.Sleep(150);
    }
  }
}
'@
[ProbeWaiting]::Watch((Join-Path $Out 'waiting.jsonl'))
