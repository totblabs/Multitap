using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Imaging;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
// What SYSTEM sees and can do on this Windows while it is locked, or while it waits to be locked by itself.
//   look.exe launch <folder> <steps> <tag>   from session 0: starts the same program as SYSTEM in the console's session, on winsta0\Winlogon
//   look.exe steps  <folder> <steps> <tag>   does the steps and writes <tag>steps.log and pictures
//   look.exe awake  <folder> <seconds> <tag> only holds PowerRequestSystemRequired, as the Host does (no request for the display)
// Steps, with commas: w8 watches for 8 s (every change is a line) and looks at the end; u300 watches until Windows is locked, at most 300 s;
// l300 until it is unlocked; g the picture by GDI, d by DXGI duplication, win the windows; off turns the display off; ctrl shift space enter esc f24 move click the input.
public static class Look {
  [DllImport("kernel32")] static extern uint WTSGetActiveConsoleSessionId();
  [DllImport("kernel32")] static extern IntPtr GetCurrentProcess();
  [DllImport("kernel32")] static extern uint GetCurrentThreadId();
  [DllImport("kernel32", SetLastError = true)] static extern IntPtr OpenProcess(uint a, bool i, uint p);
  [DllImport("kernel32", SetLastError = true)] static extern bool CloseHandle(IntPtr h);
  [DllImport("kernel32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool QueryFullProcessImageNameW(IntPtr p, uint f, StringBuilder s, ref int n);
  [DllImport("wtsapi32", SetLastError = true)] static extern bool WTSQuerySessionInformationW(IntPtr h, uint s, int c, out IntPtr b, out int n);
  [DllImport("wtsapi32")] static extern void WTSFreeMemory(IntPtr p);
  [DllImport("user32", SetLastError = true)] static extern IntPtr OpenInputDesktop(uint f, bool i, uint a);
  [DllImport("user32", SetLastError = true)] static extern bool SetThreadDesktop(IntPtr d);
  [DllImport("user32")] static extern bool CloseDesktop(IntPtr d);
  [DllImport("user32", SetLastError = true)] static extern IntPtr GetThreadDesktop(uint t);
  [DllImport("user32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool GetUserObjectInformationW(IntPtr o, int i, StringBuilder s, int n, out int needed);
  [DllImport("user32")] static extern IntPtr GetForegroundWindow();
  [DllImport("user32")] static extern uint GetWindowThreadProcessId(IntPtr w, out uint p);
  [DllImport("user32", CharSet = CharSet.Unicode)] static extern int GetClassNameW(IntPtr w, StringBuilder s, int n);
  [DllImport("user32", CharSet = CharSet.Unicode)] static extern int GetWindowTextW(IntPtr w, StringBuilder s, int n);
  [DllImport("user32")] static extern bool IsWindowVisible(IntPtr w);
  [DllImport("user32")] static extern bool IsHungAppWindow(IntPtr w);
  [StructLayout(LayoutKind.Sequential)] struct RECT { public int L, T, R, B; }
  [DllImport("user32")] static extern bool GetWindowRect(IntPtr w, out RECT r);
  [DllImport("dwmapi")] static extern int DwmGetWindowAttribute(IntPtr w, int a, out int v, int n);
  delegate bool Each(IntPtr w, IntPtr l);
  [DllImport("user32", SetLastError = true)] static extern bool EnumDesktopWindows(IntPtr d, Each e, IntPtr l);
  [DllImport("user32")] static extern int GetSystemMetrics(int i);
  [StructLayout(LayoutKind.Sequential)] struct LASTINPUT { public int size; public uint time; }
  [DllImport("user32")] static extern bool GetLastInputInfo(ref LASTINPUT i);
  [StructLayout(LayoutKind.Sequential)] struct MOUSE { public int x, y; public uint data, flags, time; public IntPtr extra; }
  [StructLayout(LayoutKind.Sequential)] struct KEY { public ushort vk, scan; public uint flags, time; public IntPtr extra; }
  [StructLayout(LayoutKind.Explicit)] struct ANY { [FieldOffset(0)] public MOUSE m; [FieldOffset(0)] public KEY k; }
  [StructLayout(LayoutKind.Sequential)] struct INPUT { public uint type; public ANY any; }
  [DllImport("user32", SetLastError = true)] static extern uint SendInput(uint n, INPUT[] i, int size);
  [DllImport("user32", SetLastError = true)] static extern IntPtr SendMessageTimeout(IntPtr w, uint m, IntPtr a, IntPtr b, uint f, uint ms, out IntPtr r);
  [DllImport("advapi32", SetLastError = true)] static extern bool OpenProcessToken(IntPtr p, uint a, out IntPtr t);
  [DllImport("advapi32", SetLastError = true)] static extern bool DuplicateTokenEx(IntPtr t, uint a, IntPtr s, int l, int k, out IntPtr o);
  [DllImport("advapi32", SetLastError = true)] static extern bool SetTokenInformation(IntPtr t, int c, ref uint v, int n);
  [DllImport("advapi32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool LookupPrivilegeValueW(string s, string n, out long l);
  [StructLayout(LayoutKind.Sequential, Pack = 4)] struct Privileges { public int Count; public long Luid; public int Attributes; }
  [DllImport("advapi32", SetLastError = true)] static extern bool AdjustTokenPrivileges(IntPtr t, bool d, ref Privileges p, int n, IntPtr o, IntPtr r);
  [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct STARTUPINFO { public int cb; public string r1, desktop, title; public int x, y, xs, ys, xc, yc, fill, flags; public short show, r2; public IntPtr r3, i, o, e; }
  [StructLayout(LayoutKind.Sequential)] struct PROCESS { public IntPtr process, thread; public int pid, tid; }
  [DllImport("advapi32", SetLastError = true, CharSet = CharSet.Unicode)] static extern bool CreateProcessAsUserW(IntPtr t, string app, string line, IntPtr pa, IntPtr ta, bool inherit, uint flags, IntPtr env, string dir, ref STARTUPINFO s, out PROCESS p);
  delegate uint Told(IntPtr context, uint type, IntPtr setting);
  [StructLayout(LayoutKind.Sequential)] struct Subscribe { public Told callback; public IntPtr context; }
  [DllImport("powrprof")] static extern uint PowerSettingRegisterNotification(ref Guid g, uint flags, ref Subscribe s, out IntPtr h);
  [DllImport("powrprof")] static extern uint PowerRegisterSuspendResumeNotification(uint flags, ref Subscribe s, out IntPtr h);
  [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)] struct REASON { public uint version, flags; public string text; public IntPtr a, b; }
  [DllImport("kernel32", SetLastError = true)] static extern IntPtr PowerCreateRequest(ref REASON r);
  [DllImport("kernel32", SetLastError = true)] static extern bool PowerSetRequest(IntPtr r, int type);

  static string folder, tag = "", who; static readonly object pen = new object();
  static void Say(string text) { lock (pen) File.AppendAllText(Path.Combine(folder, tag + who + ".log"), DateTime.UtcNow.ToString("HH:mm:ss.fff") + " " + text + "\r\n"); }
  static int Flags() { IntPtr b; int n; if (!WTSQuerySessionInformationW(IntPtr.Zero, WTSGetActiveConsoleSessionId(), 25, out b, out n)) return -2; int v = Marshal.ReadInt32(b, 16); WTSFreeMemory(b); return v; }
  static string Lock() { int f = Flags(); return f == 0 ? "LOCKED" : f == 1 ? "unlocked" : "flags " + f; }
  static string Name(IntPtr desk) { var s = new StringBuilder(128); int n; return GetUserObjectInformationW(desk, 2, s, 250, out n) ? s.ToString() : "error " + Marshal.GetLastWin32Error(); }
  static string Join() { var d = OpenInputDesktop(0, false, 0x10000000); if (d == IntPtr.Zero) return "OpenInputDesktop error " + Marshal.GetLastWin32Error(); string n = Name(d) + (SetThreadDesktop(d) ? "" : ", SetThreadDesktop error " + Marshal.GetLastWin32Error()); CloseDesktop(d); return n; }
  static string Image(IntPtr w) { uint p; if (GetWindowThreadProcessId(w, out p) == 0 || p == 0) return "no process"; var h = OpenProcess(0x1000, false, p); if (h == IntPtr.Zero) return "pid " + p + " error " + Marshal.GetLastWin32Error(); var s = new StringBuilder(400); int n = 400; if (!QueryFullProcessImageNameW(h, 0, s, ref n)) s.Append("image error " + Marshal.GetLastWin32Error()); CloseHandle(h); return Path.GetFileName(s.ToString()) + "#" + p; }
  static string Window(IntPtr w) { var c = new StringBuilder(200); GetClassNameW(w, c, 200); var t = new StringBuilder(200); GetWindowTextW(w, t, 200); int cloak = -1; DwmGetWindowAttribute(w, 14, out cloak, 4); RECT r; GetWindowRect(w, out r);
    return Image(w) + " [" + c + "] '" + t + "'" + (IsWindowVisible(w) ? "" : " hidden") + (cloak == 0 ? "" : " cloaked " + cloak) + (IsHungAppWindow(w) ? " hung" : "") + " " + r.L + "," + r.T + " " + (r.R - r.L) + "x" + (r.B - r.T); }
  static string Front() { var w = GetForegroundWindow(); return w == IntPtr.Zero ? "nothing in front" : "front " + Window(w); }
  static void Windows() { EnumDesktopWindows(GetThreadDesktop(GetCurrentThreadId()), (w, l) => { if (IsWindowVisible(w)) Say("    window " + Window(w)); return true; }, IntPtr.Zero); }
  static string Save(Bitmap b, string name) { var seen = new HashSet<int>(); long light = 0, n = 0; for (int y = 0; y < b.Height; y += 7) for (int x = 0; x < b.Width; x += 7) { var c = b.GetPixel(x, y); seen.Add(c.ToArgb()); light += c.R + c.G + c.B; n++; } b.Save(Path.Combine(folder, tag + name + ".png")); return b.Width + "x" + b.Height + ", " + seen.Count + " colours, mean " + light / (n * 3); }
  static string Gdi(string name) { try { int w = GetSystemMetrics(0), h = GetSystemMetrics(1); using (var b = new Bitmap(w, h)) { using (var g = Graphics.FromImage(b)) g.CopyFromScreen(0, 0, 0, 0, new Size(w, h)); return Save(b, name); } } catch (Exception e) { return "no picture: " + e.Message; } }

  // DXGI, by the places of its functions: no library is on this machine.
  [DllImport("dxgi")] static extern int CreateDXGIFactory1(ref Guid id, out IntPtr f);
  [DllImport("d3d11")] static extern int D3D11CreateDevice(IntPtr adapter, int type, IntPtr software, uint flags, IntPtr levels, uint count, uint sdk, out IntPtr device, IntPtr level, out IntPtr context);
  delegate int ByNumber(IntPtr o, uint i, out IntPtr r); delegate int ToBuffer(IntPtr o, IntPtr b); delegate int Query(IntPtr o, ref Guid id, out IntPtr r); delegate int Duplicate(IntPtr o, IntPtr device, out IntPtr r);
  delegate int Acquire(IntPtr o, uint ms, IntPtr info, out IntPtr r); delegate int Plain(IntPtr o); delegate int Texture(IntPtr o, IntPtr d, IntPtr initial, out IntPtr r); delegate void Copy(IntPtr o, IntPtr to, IntPtr from); delegate int MapIt(IntPtr o, IntPtr r, uint s, uint type, uint flags, IntPtr mapped); delegate void UnmapIt(IntPtr o, IntPtr r, uint s); delegate void Describe(IntPtr o, IntPtr b);
  static T Call<T>(IntPtr o, int at) { return (T)(object)Marshal.GetDelegateForFunctionPointer(Marshal.ReadIntPtr(Marshal.ReadIntPtr(o), at * IntPtr.Size), typeof(T)); }
  static string Hex(int r) { return "0x" + r.ToString("X8"); }
  static string Dxgi(string name) {
    var said = new StringBuilder(); var factoryId = new Guid("770aae78-f26f-4dba-a829-253c83d1b387"); var output1 = new Guid("00cddea8-939b-4b83-a340-a685226666cc"); var texture2D = new Guid("6f15aaf2-d208-4e89-9ab4-489535d34f9c");
    IntPtr f; int r = CreateDXGIFactory1(ref factoryId, out f); if (r < 0) return "factory " + Hex(r); IntPtr b = Marshal.AllocHGlobal(1024);
    for (uint a = 0; ; a++) { IntPtr adapter; if (Call<ByNumber>(f, 12)(f, a, out adapter) < 0) break; Call<ToBuffer>(adapter, 8)(adapter, b); string card = Marshal.PtrToStringUni(b, 128).Split('\0')[0];
      for (uint o = 0; ; o++) { IntPtr output; if (Call<ByNumber>(adapter, 7)(adapter, o, out output) < 0) { if (o == 0) said.Append("[" + card + ": no output] "); break; } Call<ToBuffer>(output, 7)(output, b);
        string screen = Marshal.PtrToStringUni(b, 32).Split('\0')[0]; int l = Marshal.ReadInt32(b, 64), t = Marshal.ReadInt32(b, 68), right = Marshal.ReadInt32(b, 72), bottom = Marshal.ReadInt32(b, 76), on = Marshal.ReadInt32(b, 80); said.Append("[" + card + " " + screen + " " + l + "," + t + " " + (right - l) + "x" + (bottom - t) + (on != 0 ? "" : " not attached") + ": "); if (on == 0) { said.Append("] "); continue; }
        IntPtr device, context; r = D3D11CreateDevice(adapter, 0, IntPtr.Zero, 0x20, IntPtr.Zero, 0, 7, out device, IntPtr.Zero, out context); if (r < 0) { said.Append("device " + Hex(r) + "] "); continue; }
        IntPtr one, copyOf; Call<Query>(output, 0)(output, ref output1, out one); var clock = Stopwatch.StartNew(); r = Call<Duplicate>(one, 22)(one, device, out copyOf); if (r < 0) { said.Append("DuplicateOutput " + Hex(r) + "] "); continue; }
        // The first frame of a duplication is the whole desktop, at once; one without a picture (the pointer alone) is given back.
        string got = null; for (int i = 0; got == null && clock.ElapsedMilliseconds < 2500; i++) { IntPtr resource; r = Call<Acquire>(copyOf, 8)(copyOf, 500, b, out resource); if (r < 0) { if (r == unchecked((int)0x887A0027)) continue; got = "AcquireNextFrame " + Hex(r); break; }
          long presented = Marshal.ReadInt64(b); IntPtr texture; Call<Query>(resource, 0)(resource, ref texture2D, out texture); Call<Describe>(texture, 10)(texture, b); int w = Marshal.ReadInt32(b), h = Marshal.ReadInt32(b, 4), format = Marshal.ReadInt32(b, 16); long ms = clock.ElapsedMilliseconds;
          Marshal.WriteInt32(b, 8, 1); Marshal.WriteInt32(b, 12, 1); Marshal.WriteInt32(b, 28, 3); Marshal.WriteInt32(b, 32, 0); Marshal.WriteInt32(b, 36, 0x20000); Marshal.WriteInt32(b, 40, 0); IntPtr staging; int made = Call<Texture>(device, 5)(device, b, IntPtr.Zero, out staging); if (made < 0) { got = "staging " + Hex(made); break; }
          Call<Copy>(context, 47)(context, staging, texture); int map = Call<MapIt>(context, 14)(context, staging, 0, 1, 0, b); if (map < 0) { got = "map " + Hex(map); break; } IntPtr bits = Marshal.ReadIntPtr(b); int pitch = Marshal.ReadInt32(b, 8);
          if (format == 87) using (var whole = new Bitmap(w, h, pitch, PixelFormat.Format32bppRgb, bits)) using (var own = new Bitmap(whole)) got = "frame after " + ms + " ms, presented " + (presented != 0) + ", " + Save(own, name + "-" + a + o); else got = "frame of format " + format;
          Call<UnmapIt>(context, 15)(context, staging, 0); Call<Plain>(copyOf, 14)(copyOf); }
        said.Append((got ?? "no frame within " + clock.ElapsedMilliseconds + " ms") + "] "); Marshal.Release(copyOf); Marshal.Release(device); Marshal.Release(context); } }
    return said.ToString(); }

  static uint Put(INPUT i) { uint n = SendInput(1, new[] { i }, Marshal.SizeOf(typeof(INPUT))); if (n != 1) Say("    SendInput error " + Marshal.GetLastWin32Error()); return n; }
  static void Press(ushort vk) { var i = new INPUT { type = 1 }; i.any.k = new KEY { vk = vk }; Put(i); Thread.Sleep(60); i.any.k.flags = 2; Put(i); }
  static void Mouse(int dx, int dy, uint flags) { var m = new INPUT { type = 0 }; m.any.m = new MOUSE { x = dx, y = dy, flags = flags }; Put(m); }
  static void Off() { IntPtr answer; SendMessageTimeout((IntPtr)0xffff, 0x112, (IntPtr)0xF170, (IntPtr)2, 2, 3000, out answer); }
  // A thread of its own on the desktop that has the input now: a thread with a window or a hook cannot change desktops.
  static string On(Func<string> what, int ms = 8000) { string said = null; var t = new Thread(() => { try { said = Join() + " | " + what(); } catch (Exception e) { said = "ERROR " + e.Message; } }); t.IsBackground = true; t.Start(); return t.Join(ms) ? said : "hangs"; }
  static string Lockers() { var all = new List<string>(); foreach (var name in new[] { "LockApp", "LogonUI" }) foreach (var p in Process.GetProcessesByName(name)) try { bool asleep = true; foreach (ProcessThread t in p.Threads) if (t.ThreadState != System.Diagnostics.ThreadState.Wait || t.WaitReason != ThreadWaitReason.Suspended) asleep = false; all.Add(name + "#" + p.Id + (asleep ? " suspended" : "")); } catch (Exception) { } return all.Count == 0 ? "no LockApp, no LogonUI" : string.Join(", ", all); }
  static string Idle() { var i = new LASTINPUT { size = 8 }; GetLastInputInfo(ref i); return ((uint)Environment.TickCount - i.time) / 1000 + " s since input"; }

  static readonly List<Told> kept = new List<Told>(); static volatile string display = "?";
  static void Tell(string name, string id) { var g = new Guid(id); Told told = (c, type, s) => { try { int v = s == IntPtr.Zero ? -1 : Marshal.ReadInt32(s, 20); if (name == "display") display = v == 0 ? "off" : v == 1 ? "on" : v == 2 ? "dimmed" : "" + v; Say("  * " + name + " = " + v + " (" + Lock() + ")"); } catch (Exception) { } return 0; }; kept.Add(told); var to = new Subscribe { callback = told }; IntPtr h; uint r = PowerSettingRegisterNotification(ref g, 2, ref to, out h); if (r != 0) Say("no news of " + name + ": " + r); }
  static void TellSleep() { Told told = (c, type, s) => { Say("  * power broadcast " + type + (type == 4 ? " (suspend)" : type == 7 ? " (resumed, a person)" : type == 18 ? " (resumed by itself)" : "") + " (" + Lock() + ")"); return 0; }; kept.Add(told); var to = new Subscribe { callback = told }; IntPtr h; PowerRegisterSuspendResumeNotification(2, ref to, out h); }

  static bool Watch(int ms, int until) {
    string last = "", lockers = Lockers(); var t = Stopwatch.StartNew(); var wall = DateTime.UtcNow; long asked = 0;
    while (t.ElapsedMilliseconds < ms) {
      if (t.ElapsedMilliseconds - asked > 700) { asked = t.ElapsedMilliseconds; lockers = Lockers(); }
      var now = Lock() + "; display " + display + "; " + On(Front) + "; " + lockers; if (now != last) { last = now; Say("  +" + t.ElapsedMilliseconds + " ms: " + now + "; " + Idle()); }
      var gap = DateTime.UtcNow - wall; wall = DateTime.UtcNow; if (gap.TotalSeconds > 5) Say("  *** nothing ran for " + gap.TotalSeconds.ToString("0") + " s");
      if (until >= 0 && Flags() == until) { Say("  " + Lock() + " after " + t.ElapsedMilliseconds + " ms; " + Idle()); return true; } Thread.Sleep(40); }
    return false; }
  static void Steps(string steps) {
    Say("session " + Process.GetCurrentProcess().SessionId + " as " + Environment.UserName + ": " + steps + "; " + Lock()); int n = 0;
    Tell("display", "6fe69556-704a-47a0-8f24-c28d936fda47"); Tell("session display", "2b84c20e-ad23-4ddf-93db-05ffbd7efca5"); Tell("presence", "3c0f4548-c03f-4c4d-b9f2-237ede686376"); TellSleep(); Thread.Sleep(300); bool wasLocked = Flags() == 0;
    foreach (var s in steps.Split(',')) { n++; string at = n + "-" + s; int seconds; bool timed = int.TryParse(s.Substring(1), out seconds);
      if (timed && s[0] == 'w') { Say(s); Watch(1000 * seconds, -1); } else if (timed && s[0] == 'u') { Say(s); if (!Watch(1000 * seconds, 0)) { Say("  not locked within " + seconds + " s"); } else wasLocked = true; } else if (timed && s[0] == 'l') { Say(s); Watch(1000 * seconds, 1); }
      else Say(s + ": " + On(() => { switch (s) { case "win": Windows(); break; case "g": return Gdi(at); case "d": return Dxgi(at); case "off": Off(); break; case "ctrl": Press(0x11); break; case "space": Press(0x20); break; case "enter": Press(0x0D); break; case "esc": Press(0x1B); break; case "f24": Press(0x87); break; case "shift": Press(0x10); break;
        case "move": Mouse(3, 3, 1); Mouse(-3, -3, 1); break; case "click": Mouse(0, 0, 2); Mouse(0, 0, 4); break; default: return "unknown"; } return "done"; }, 20000) + (timed ? "" : "; " + Lock() + ", display " + display));
      if (wasLocked && Flags() == 1) { Say("UNLOCKED; " + On(Front)); break; } }
    Say("END"); }
  static void Launch(string self, string steps) {
    Say("session " + Process.GetCurrentProcess().SessionId + ", input desktop " + Join()); IntPtr t, o; OpenProcessToken(GetCurrentProcess(), 0xF01FF, out t);
    foreach (var name in new[] { "SeTcbPrivilege", "SeAssignPrimaryTokenPrivilege", "SeIncreaseQuotaPrivilege" }) { long id; LookupPrivilegeValueW(null, name, out id); var p = new Privileges { Count = 1, Luid = id, Attributes = 2 }; AdjustTokenPrivileges(t, false, ref p, 0, IntPtr.Zero, IntPtr.Zero); }
    DuplicateTokenEx(t, 0xF01FF, IntPtr.Zero, 2, 1, out o); uint s = WTSGetActiveConsoleSessionId(); SetTokenInformation(o, 12, ref s, 4);
    var info = new STARTUPINFO { desktop = "winsta0\\Winlogon" }; info.cb = Marshal.SizeOf(typeof(STARTUPINFO)); PROCESS made; bool ok = CreateProcessAsUserW(o, null, "\"" + self + "\" steps \"" + folder + "\" \"" + steps + "\" " + tag, IntPtr.Zero, IntPtr.Zero, false, 0x08000000, IntPtr.Zero, folder, ref info, out made); Say("started in session " + s + ": " + ok + " " + (ok ? 0 : Marshal.GetLastWin32Error())); }
  public static void Main(string[] a) {
    who = a[0]; folder = a[1]; if (a.Length > 3) tag = a[3];
    try { if (who == "launch") Launch(Process.GetCurrentProcess().MainModule.FileName, a[2]); else if (who == "awake") { var r = new REASON { flags = 1, text = "Multitap Host stays reachable" }; var h = PowerCreateRequest(ref r); Say("system required: " + PowerSetRequest(h, 1) + " " + Marshal.GetLastWin32Error()); Thread.Sleep(1000 * int.Parse(a[2])); } else Steps(a[2]); }
    catch (Exception e) { Say("ERROR " + e); Say("END"); }
  }
}
