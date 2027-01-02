// The desktop's side of the sound test: what Windows has of output devices, and a 440 Hz tone played as programs play (WASAPI, shared). speaker.ps1
// compiles it with Windows PowerShell's own Add-Type, so nothing is installed. Never on a machine somebody uses: tone plays, show takes a device away.
//   sound.exe list                                  one line of JSON: the sound services, every output device in every state, the default, the USB and sound devices Windows knows
//   sound.exe watch <file> <stop file>              every change of the output devices, a line of JSON each, until the stop file is there
//   sound.exe tone <file> <seconds> <limit> [once]  plays so many seconds. Without a device it waits for one and follows the default, as browsers do, for <limit> seconds
//                                                   at most; once: it asks for a device when it starts and never again, as some games do
//   sound.exe work <program> [<program> ...]        processor time, handles and threads of each process of these names, and of the whole machine
//   sound.exe show <device id> <0|1>                0 takes an output device away from every program while the card stays, as when a monitor with speakers goes; 1 gives it back
//   sound.exe flap <device id> <0|1> <n> <ms>      an output device that is there (1) or is not (0) goes and comes n times as fast as Windows takes it, is there for <ms>, and is gone:
//                                                   what the records of a real PC show as its stream begins. n has to end with the device there
//   sound.exe load <seconds> <percent>              keeps the processors busy, as another program of this desktop does. Below 100 as a game: half of its threads (one for each processor)
//                                                   never rest, the others work a part of every 10 ms
//   sound.exe record <file> <stop file>             what the default output is given to play: 16 bit, one channel, the output's own rate, zeros where nothing played, so that a place in the file is a time. One line
//                                                   at the end: when the first sample was played ("from"), the rate, and every place where Windows gave nothing
//   sound.exe card <instance id> <0|1>              0 switches a device off as Device Manager does, 1 on again
//   sound.exe choose <device id>                    makes an output device the default, as a person does on the sound page
// TONE_SWEEP=1: instead of 440 Hz a tone that rises from 1 to 5 kHz within four seconds, again and again: each moment of it says which moment of the program it is (size-sound.mjs).
// Times ("at") are milliseconds since 1970. The left side plays at a quarter of full scale, the right side at an eighth.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

[StructLayout(LayoutKind.Sequential)] struct Key { public Guid Set; public int Id; public Key(string set, int id) { Set = new Guid(set); Id = id; } }
[StructLayout(LayoutKind.Sequential)] struct Value { public ushort Type, A, B, C; public IntPtr First, Second; }
[ComImport, Guid("886d8eeb-8cf2-4446-8d02-cdba1dbdcf99"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)] interface IStore {
  [PreserveSig] int GetCount(out int count); [PreserveSig] int GetAt(int index, out Key key); [PreserveSig] int GetValue(ref Key key, out Value value); }
[ComImport, Guid("D666063F-1587-4E43-81F1-B948E807363F"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)] interface IDevice {
  [PreserveSig] int Activate(ref Guid kind, int context, IntPtr parameters, [MarshalAs(UnmanagedType.IUnknown)] out object made);
  [PreserveSig] int OpenPropertyStore(int access, out IStore store); [PreserveSig] int GetId([MarshalAs(UnmanagedType.LPWStr)] out string id); [PreserveSig] int GetState(out int state); }
[ComImport, Guid("0BD7A1BE-7A1A-44DB-8397-CC5392387B5E"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)] interface IDevices {
  [PreserveSig] int GetCount(out int count); [PreserveSig] int Item(int index, out IDevice device); }
[ComImport, Guid("7991EEC9-7E89-4D85-8390-6C703CEC60C0"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)] interface INotify {
  [PreserveSig] int OnDeviceStateChanged([MarshalAs(UnmanagedType.LPWStr)] string id, int state); [PreserveSig] int OnDeviceAdded([MarshalAs(UnmanagedType.LPWStr)] string id);
  [PreserveSig] int OnDeviceRemoved([MarshalAs(UnmanagedType.LPWStr)] string id); [PreserveSig] int OnDefaultDeviceChanged(int flow, int role, [MarshalAs(UnmanagedType.LPWStr)] string id);
  [PreserveSig] int OnPropertyValueChanged([MarshalAs(UnmanagedType.LPWStr)] string id, Key key); }
[ComImport, Guid("A95664D2-9614-4F35-A746-DE8DB63617E6"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)] interface IEnumerator {
  [PreserveSig] int EnumAudioEndpoints(int flow, int states, out IDevices devices); [PreserveSig] int GetDefaultAudioEndpoint(int flow, int role, out IDevice device);
  [PreserveSig] int GetDevice([MarshalAs(UnmanagedType.LPWStr)] string id, out IDevice device); [PreserveSig] int RegisterEndpointNotificationCallback(INotify notify); [PreserveSig] int UnregisterEndpointNotificationCallback(INotify notify); }
[ComImport, Guid("BCDE0395-E52F-467C-8E3D-C4579291692E")] class Enumerator { }
[ComImport, Guid("1CB9AD4C-DBFA-4c32-B178-C2F568A703B2"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)] interface IClient {
  [PreserveSig] int Initialize(int share, uint flags, long length, long period, IntPtr format, IntPtr session); [PreserveSig] int GetBufferSize(out uint frames); [PreserveSig] int GetStreamLatency(out long latency);
  [PreserveSig] int GetCurrentPadding(out uint frames); [PreserveSig] int IsFormatSupported(int share, IntPtr format, out IntPtr closest); [PreserveSig] int GetMixFormat(out IntPtr format);
  [PreserveSig] int GetDevicePeriod(out long usual, out long least); [PreserveSig] int Start(); [PreserveSig] int Stop(); [PreserveSig] int Reset(); [PreserveSig] int SetEventHandle(IntPtr handle);
  [PreserveSig] int GetService(ref Guid kind, [MarshalAs(UnmanagedType.IUnknown)] out object service); }
[ComImport, Guid("F294ACFC-3146-4483-A7BF-ADDCA7C260E2"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)] interface IRender {
  [PreserveSig] int GetBuffer(uint frames, out IntPtr data); [PreserveSig] int ReleaseBuffer(uint frames, uint flags); }
[ComImport, Guid("C8ADBD64-E71E-48A0-A4DE-185C395CD317"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)] interface ICapture {
  [PreserveSig] int GetBuffer(out IntPtr data, out uint frames, out uint flags, out ulong position, out ulong counter); [PreserveSig] int ReleaseBuffer(uint frames); [PreserveSig] int GetNextPacketSize(out uint frames); }
[ComImport, Guid("CD63314F-3FBA-4a1b-812C-EF96358728E7"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)] interface IClock {
  [PreserveSig] int GetFrequency(out ulong frequency); [PreserveSig] int GetPosition(out ulong position, out ulong counter); }
[ComImport, Guid("5CDF2C82-841E-4546-9722-0CF74078229A"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)] interface IVolume {
  [PreserveSig] int A(IntPtr x); [PreserveSig] int B(IntPtr x); [PreserveSig] int GetChannelCount(out int count); [PreserveSig] int SetMasterVolumeLevel(float db, ref Guid by); [PreserveSig] int SetMasterVolumeLevelScalar(float level, ref Guid by);
  [PreserveSig] int GetMasterVolumeLevel(out float db); [PreserveSig] int GetMasterVolumeLevelScalar(out float level); [PreserveSig] int C(int n, float db, ref Guid by); [PreserveSig] int D(int n, float level, ref Guid by);
  [PreserveSig] int E(int n, out float db); [PreserveSig] int F(int n, out float level); [PreserveSig] int SetMute(int mute, ref Guid by); [PreserveSig] int GetMute(out int mute); }
// What the sound page of Windows' settings uses for "Disable".
[ComImport, Guid("f8679f50-850a-41cf-9c72-430f290290c8"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)] interface IPolicy {
  [PreserveSig] int P1(); [PreserveSig] int P2(); [PreserveSig] int P3(); [PreserveSig] int P4(); [PreserveSig] int P5(); [PreserveSig] int P6(); [PreserveSig] int P7(); [PreserveSig] int P8(); [PreserveSig] int P9(); [PreserveSig] int P10();
  [PreserveSig] int SetDefaultEndpoint([MarshalAs(UnmanagedType.LPWStr)] string id, int role); [PreserveSig] int SetEndpointVisibility([MarshalAs(UnmanagedType.LPWStr)] string id, int visible); }
[ComImport, Guid("870af99c-171d-4f9e-af0d-e63df40c2bc9")] class Policy { }

class Lines {
  readonly string file; readonly object gate = new object(); public Lines(string file) { this.file = file; }
  [DllImport("kernel32")] static extern void GetSystemTimePreciseAsFileTime(out long time);
  public static double Now() { long t; GetSystemTimePreciseAsFileTime(out t); return (t - 116444736000000000L) / 10000.0; }
  public static string Text(object v) {
    if (v == null) return "null"; if (v is bool) return (bool)v ? "true" : "false"; if (v is double) return ((double)v).ToString("0.###", CultureInfo.InvariantCulture); if (v is float) return ((float)v).ToString("0.####", CultureInfo.InvariantCulture);
    if (v is int || v is uint || v is long || v is ulong) return Convert.ToString(v, CultureInfo.InvariantCulture);
    var list = v as IEnumerable<object>; if (list != null) { var parts = new List<string>(); foreach (var one in list) parts.Add(Text(one)); return "[" + string.Join(",", parts.ToArray()) + "]"; }
    var raw = v as Raw; if (raw != null) return raw.Json;
    var s = new StringBuilder("\""); foreach (char c in v.ToString()) { if (c == '"' || c == '\\') s.Append('\\').Append(c); else if (c < 32 || c > 126) s.Append("\\u").Append(((int)c).ToString("x4")); else s.Append(c); } return s.Append('"').ToString();
  }
  public class Raw { public string Json; }
  public static Raw Row(params object[] pairs) { var s = new StringBuilder("{"); for (int i = 0; i < pairs.Length; i += 2) { if (i > 0) s.Append(','); s.Append(Text(pairs[i])).Append(':').Append(Text(pairs[i + 1])); } return new Raw { Json = s.Append('}').ToString() }; }
  public void Say(string what, params object[] pairs) {
    var all = new object[pairs.Length + 4]; all[0] = "at"; all[1] = Now(); all[2] = "event"; all[3] = what; pairs.CopyTo(all, 4); var line = Encoding.ASCII.GetBytes(Row(all).Json + "\n");
    lock (gate) using (var f = new FileStream(file, FileMode.Append, FileAccess.Write, FileShare.ReadWrite | FileShare.Delete)) f.Write(line, 0, line.Length);
  }
}

[ClassInterface(ClassInterfaceType.None)] class Watch : INotify {
  readonly Lines lines; public readonly AutoResetEvent Changed = new AutoResetEvent(false); public Watch(Lines lines) { this.lines = lines; }
  public int OnDeviceStateChanged(string id, int state) { lines.Say("state", "id", id, "state", Desk.State(state)); return 0; }
  public int OnDeviceAdded(string id) { lines.Say("added", "id", id); return 0; }
  public int OnDeviceRemoved(string id) { lines.Say("removed", "id", id); return 0; }
  public int OnDefaultDeviceChanged(int flow, int role, string id) { if (flow == 0 && role == 0) { lines.Say("default", "id", id); Changed.Set(); } return 0; }
  public int OnPropertyValueChanged(string id, Key key) { return 0; }
}

static class Desk {
  public static string State(int s) { return s == 1 ? "active" : s == 2 ? "disabled" : s == 4 ? "absent" : s == 8 ? "unplugged" : s.ToString(); }
  public static string Hex(int hr) { return "0x" + hr.ToString("X8"); }
  public static string Id(IDevice d) { string id; return d != null && d.GetId(out id) >= 0 ? id : null; }
  public static string Name(IDevice d) {
    IStore store; if (d == null || d.OpenPropertyStore(0, out store) < 0) return null; var key = new Key("a45c254e-df1c-4efd-8020-67d146a850e0", 14); Value v;
    return store.GetValue(ref key, out v) >= 0 && v.Type == 31 ? Marshal.PtrToStringUni(v.First) : null; }
  public static IDevice Default(IEnumerator all) { IDevice d; return all.GetDefaultAudioEndpoint(0, 0, out d) >= 0 ? d : null; }

  [DllImport("cfgmgr32", CharSet = CharSet.Unicode)] static extern int CM_Get_Device_ID_List_SizeW(out uint length, string filter, uint flags);
  [DllImport("cfgmgr32", CharSet = CharSet.Unicode)] static extern int CM_Get_Device_ID_ListW(string filter, [Out] char[] list, uint length, uint flags);
  [DllImport("cfgmgr32", CharSet = CharSet.Unicode)] static extern int CM_Locate_DevNodeW(out uint node, string id, uint flags);
  [DllImport("cfgmgr32", CharSet = CharSet.Unicode)] static extern int CM_Get_DevNode_Registry_PropertyW(uint node, uint property, IntPtr type, [Out] byte[] data, ref uint length, uint flags);
  [DllImport("cfgmgr32")] static extern int CM_Get_DevNode_Status(out uint status, out uint problem, uint node, uint flags);
  [DllImport("cfgmgr32")] static extern int CM_Disable_DevNode(uint node, uint flags);
  [DllImport("cfgmgr32")] static extern int CM_Enable_DevNode(uint node, uint flags);
  static int Card(string id, bool on) { uint node; int cr = CM_Locate_DevNodeW(out node, id, 1); if (cr == 0) cr = on ? CM_Enable_DevNode(node, 0) : CM_Disable_DevNode(node, 5); Console.WriteLine(Lines.Row("at", Lines.Now(), "answer", cr).Json); return cr == 0 ? 0 : 1; }
  static int Choose(string id) { int hr = 0; for (int role = 0; role < 3 && hr >= 0; role++) hr = ((IPolicy)new Policy()).SetDefaultEndpoint(id, role); Console.WriteLine(Lines.Row("at", Lines.Now(), "answer", Hex(hr)).Json); return hr < 0 ? 1 : 0; }
  static int Flap(string id, bool on, int changes, int held) {
    if (on == (changes % 2 != 0)) { Console.Error.WriteLine("the last change has to leave it there"); return 2; }
    timeBeginPeriod(1); var policy = (IPolicy)new Policy(); var times = new List<object>(); int hr = 0; double began = Lines.Now();
    for (int i = 0; i < changes && hr >= 0; i++) { on = !on; hr = policy.SetEndpointVisibility(id, on ? 1 : 0); times.Add(Math.Round(Lines.Now() - began, 1)); }
    if (hr >= 0) { Thread.Sleep(held); hr = policy.SetEndpointVisibility(id, 0); } Console.WriteLine(Lines.Row("at", began, "changes", times, "goneAt", Lines.Now(), "answer", Hex(hr)).Json); return hr < 0 ? 1 : 0;
  }
  static string[] Ids(string under, bool present) {
    uint length, flags = 1u | (present ? 0x100u : 0u); if (CM_Get_Device_ID_List_SizeW(out length, under, flags) != 0) return new string[0];
    var list = new char[length + 2]; if (CM_Get_Device_ID_ListW(under, list, length, flags) != 0) return new string[0]; return new string(list).Split(new[] { '\0' }, StringSplitOptions.RemoveEmptyEntries); }
  static string Of(uint node, uint property) { var data = new byte[1024]; uint length = 1024; return CM_Get_DevNode_Registry_PropertyW(node, property, IntPtr.Zero, data, ref length, 0) == 0 && length > 1 ? Encoding.Unicode.GetString(data, 0, (int)length).Split('\0')[0] : null; }
  // Also what Windows only remembers (here: false), as Device Manager shows with "Show hidden devices".
  static List<object> Nodes() {
    var rows = new List<object>();
    foreach (var under in new[] { "USB", "SWD\\MMDEVAPI", "HDAUDIO", "ROOT\\MEDIA" }) {
      var present = new HashSet<string>(Ids(under, true), StringComparer.OrdinalIgnoreCase);
      foreach (var id in Ids(under, false)) { uint node, status = 0, problem = 0; if (CM_Locate_DevNodeW(out node, id, 1) != 0) continue; var here = present.Contains(id); if (here) CM_Get_DevNode_Status(out status, out problem, node, 0);
        rows.Add(Lines.Row("id", id, "here", here, "name", Of(node, 13) ?? Of(node, 1), "driver", Of(node, 5), "problem", (int)problem)); } }
    return rows; }
  static string Service(string name) { try { var s = new System.ServiceProcess.ServiceController(name); return s.Status.ToString(); } catch (Exception) { return "none"; } }

  static int List() {
    var all = (IEnumerator)new Enumerator(); var rows = new List<object>(); IDevices devices; int count = 0, hr = all.EnumAudioEndpoints(0, 15, out devices); if (hr >= 0) devices.GetCount(out count);
    for (int i = 0; i < count; i++) { IDevice d; int state; if (devices.Item(i, out d) < 0) continue; d.GetState(out state); rows.Add(Lines.Row("id", Id(d), "name", Name(d), "state", State(state))); }
    IDevice first; int asked = all.GetDefaultAudioEndpoint(0, 0, out first);
    Console.WriteLine(Lines.Row("at", Lines.Now(), "audio", Service("Audiosrv"), "builder", Service("AudioEndpointBuilder"), "listed", Hex(hr), "outputs", rows, "default", asked >= 0 ? Id(first) : null, "defaultName", asked >= 0 ? Name(first) : null, "asked", Hex(asked), "nodes", Nodes()).Json); return 0;
  }
  // A clock of the highest priority that wants its turn every millisecond: where it does not get it for 10 ms or more, the whole machine stood still, not the program that is tested.
  static void Beat(Lines lines, Func<bool> over) {
    timeBeginPeriod(1); Process.GetCurrentProcess().PriorityClass = ProcessPriorityClass.High; var clock = Stopwatch.StartNew(); double last = 0;
    var t = new Thread(() => { while (!over()) { Thread.Sleep(1); double now = clock.Elapsed.TotalMilliseconds; if (now - last >= 10) lines.Say("stood", "ms", now - last); last = now; } }); t.IsBackground = true; t.Priority = ThreadPriority.Highest; t.Start();
  }
  // The same clock as an ordinary program has it, in a process of its own (the one above is never kept waiting by other programs): where it waits, every processor was taken by others, as for the driver's own
  // thread that brings the speaker its sound. The second's mean hides that: a third of a second with every processor full is 50 % of it.
  static int Turn(string file, string stop) {
    timeBeginPeriod(1); var lines = new Lines(file); lines.Say("turns", "priority", Process.GetCurrentProcess().BasePriority); var clock = Stopwatch.StartNew(); double last = 0;
    for (int n = 1; n % 200 != 0 || !File.Exists(stop); n++) { Thread.Sleep(1); double now = clock.Elapsed.TotalMilliseconds; if (now - last >= 15) lines.Say("waited", "ms", now - last); last = clock.Elapsed.TotalMilliseconds; } return 0;
  }
  // Once a second how busy all processors were, in each quarter of it too, and above a third of them by whom ("name percent", of all processors): a program of Windows' own that takes them for a while makes holes too.
  [DllImport("ntdll")] static extern int NtQuerySystemInformation(int what, IntPtr data, int size, out int needed);
  static Dictionary<long, KeyValuePair<string, double>> Times() {
    var all = new Dictionary<long, KeyValuePair<string, double>>(); int size = 1 << 20, needed; var data = Marshal.AllocHGlobal(size);
    try {
      while (NtQuerySystemInformation(5, data, size, out needed) != 0) { if (size > 1 << 25) return all; Marshal.FreeHGlobal(data); size *= 2; data = Marshal.AllocHGlobal(size); }
      for (var p = data; ; ) { int length = (ushort)Marshal.ReadInt16(p, 56); var text = Marshal.ReadIntPtr(p, 64); long id = Marshal.ReadInt64(p, 80); all[id] = new KeyValuePair<string, double>((text == IntPtr.Zero ? "Idle" : Marshal.PtrToStringUni(text, length / 2)) + ":" + id, (Marshal.ReadInt64(p, 40) + Marshal.ReadInt64(p, 48)) / 1e4); int next = Marshal.ReadInt32(p); if (next == 0) break; p = new IntPtr(p.ToInt64() + next); }
    } finally { Marshal.FreeHGlobal(data); } return all;
  }
  static void Load(Lines lines, Func<bool> over) {
    var t = new Thread(() => { long i0, k0, u0, i1, k1, u1; GetSystemTimes(out i0, out k0, out u0); var was = Times();
      while (!over()) { var quarters = new List<object>(); long qi = i0, qa = k0 + u0; i1 = i0; k1 = k0; u1 = u0;
        for (int q = 0; q < 4; q++) { Thread.Sleep(250); GetSystemTimes(out i1, out k1, out u1); if (k1 + u1 > qa) quarters.Add(Math.Round(100 - (i1 - qi) * 100.0 / (k1 + u1 - qa))); qi = i1; qa = k1 + u1; } var now = Times(); double whole = (k1 - k0 + u1 - u0) / 1e4, busy = whole - (i1 - i0) / 1e4; if (whole <= 0) continue; var by = new List<KeyValuePair<string, double>>();
        foreach (var p in now) { KeyValuePair<string, double> before; if (p.Key != 0) by.Add(new KeyValuePair<string, double>(p.Value.Key, (p.Value.Value - (was.TryGetValue(p.Key, out before) && before.Key == p.Value.Key ? before.Value : 0)) / whole * 100)); }
        by.Sort((a, b) => b.Value.CompareTo(a.Value)); var top = new List<object>(); if (busy / whole > 0.33) for (int n = 0; n < 5 && n < by.Count; n++) top.Add(by[n].Key + " " + Math.Round(by[n].Value));
        lines.Say("busy", "percent", Math.Round(busy / whole * 100), "top", top, "quarters", quarters); i0 = i1; k0 = k1; u0 = u1; was = now; } }); t.IsBackground = true; t.Priority = ThreadPriority.AboveNormal; t.Start();
  }
  static int WatchIt(string file, string stop) {
    bool ends = false; var lines = new Lines(file); Beat(lines, () => ends); Load(lines, () => ends); var watch = new Watch(lines); var all = (IEnumerator)new Enumerator(); int hr = all.RegisterEndpointNotificationCallback(watch); var d = Default(all); lines.Say("watching", "registered", Hex(hr), "default", Id(d), "name", Name(d));
    string last = Id(d); while (!File.Exists(stop)) { Thread.Sleep(20); d = Default(all); var id = Id(d); if (id != last) { last = id; lines.Say("isDefault", "id", id, "name", Name(d)); } }
    ends = true; all.UnregisterEndpointNotificationCallback(watch); lines.Say("end"); return 0;
  }

  [DllImport("winmm")] static extern int timeBeginPeriod(int ms);
  [StructLayout(LayoutKind.Sequential, Pack = 2)] struct Wave { public ushort Tag, Channels; public uint Rate, Bytes; public ushort Align, Bits, More; }
  static int Tone(string file, double seconds, double limit, bool once) {
    timeBeginPeriod(1); Process.GetCurrentProcess().PriorityClass = ProcessPriorityClass.High; Thread.CurrentThread.Priority = ThreadPriority.Highest;
    var lines = new Lines(file); var watch = new Watch(lines); var all = (IEnumerator)new Enumerator(); int hr = all.RegisterEndpointNotificationCallback(watch); lines.Say("start", "seconds", seconds, "limit", limit, "once", once, "registered", Hex(hr));
    var began = Stopwatch.StartNew(); double phase = 0, played = 0; bool told = false, sweep = Environment.GetEnvironmentVariable("TONE_SWEEP") == "1"; long given = 0; int late = 0;
    while (played < seconds - 0.0005) {
      if (began.Elapsed.TotalSeconds > limit) { lines.Say("gaveUp", "played", played); return 3; }
      var device = Default(all); object made; var kind = typeof(IClient).GUID;
      if (device == null) { if (!told) lines.Say("none"); told = true; if (once) return 3; watch.Changed.WaitOne(250); continue; }
      told = false; string id = Id(device); if ((hr = device.Activate(ref kind, 23, IntPtr.Zero, out made)) < 0) { lines.Say("refused", "step", "activate", "error", Hex(hr), "id", id); if (once) return 3; watch.Changed.WaitOne(250); continue; }
      float volume = -1; int mute = -1; object held; var volumeKind = typeof(IVolume).GUID; if (device.Activate(ref volumeKind, 23, IntPtr.Zero, out held) >= 0) { var v = (IVolume)held; v.GetMasterVolumeLevelScalar(out volume); v.GetMute(out mute); }
      var client = (IClient)made; IntPtr format; uint size = 0; object service = null, timing = null; string step = "format"; hr = client.GetMixFormat(out format); var wave = new Wave();
      if (hr >= 0) { wave = (Wave)Marshal.PtrToStructure(format, typeof(Wave)); step = "initialize"; hr = client.Initialize(0, 0, 3000000, 0, format, IntPtr.Zero); }
      if (hr >= 0) { step = "size"; hr = client.GetBufferSize(out size); } if (hr >= 0) { step = "render"; kind = typeof(IRender).GUID; hr = client.GetService(ref kind, out service); } if (hr >= 0) { step = "clock"; kind = typeof(IClock).GUID; hr = client.GetService(ref kind, out timing); }
      if (hr < 0 || (wave.Bits != 32 && wave.Bits != 16)) { lines.Say("refused", "step", step, "error", Hex(hr), "id", id, "bits", (int)wave.Bits); if (once) return 3; watch.Changed.WaitOne(250); continue; }
      var render = (IRender)service; var clock = (IClock)timing; ulong frequency; clock.GetFrequency(out frequency); double rate = wave.Rate, step440 = 2 * Math.PI * 440 / rate; long wanted = (long)Math.Round((seconds - played) * rate), written = 0; bool started = false, moved = false; ulong position = 0, counter = 0; var second = Stopwatch.StartNew();
      lines.Say("open", "id", id, "name", Name(device), "rate", wave.Rate, "channels", (int)wave.Channels, "bits", (int)wave.Bits, "volume", volume, "muted", mute, "buffer", size);
      while (true) {
        uint padding; if ((hr = client.GetCurrentPadding(out padding)) < 0) break;
        if (started && padding == 0 && written < wanted) { late++; lines.Say("late", "written", written); }
        uint room = (uint)Math.Min(size - padding, wanted - written);
        if (room > 0) {
          IntPtr data; if ((hr = render.GetBuffer(room, out data)) < 0) break; var bytes = new byte[room * wave.Align]; int width = wave.Bits / 8;
          for (int i = 0, o = 0; i < room; i++, o += wave.Align) { double s = Math.Sin(phase); phase += sweep ? 2 * Math.PI * (1000 + 1000 * (given++ / rate % 4)) / rate : step440; if (phase > 2 * Math.PI) phase -= 2 * Math.PI;
            for (int c = 0; c < Math.Min((int)wave.Channels, 2); c++) { double v = s * (c == 0 ? 0.25 : 0.125); if (width == 4) Buffer.BlockCopy(BitConverter.GetBytes((float)v), 0, bytes, o + c * 4, 4); else Buffer.BlockCopy(BitConverter.GetBytes((short)Math.Round(v * 32767)), 0, bytes, o + c * 2, 2); } }
          Marshal.Copy(bytes, 0, data, bytes.Length); if ((hr = render.ReleaseBuffer(room, 0)) < 0) break; written += room;
          if (!started) { if ((hr = client.Start()) < 0) { step = "start"; break; } started = true; lines.Say("plays", "id", id); }
        } else if (written >= wanted && padding == 0) break;
        if (second.ElapsedMilliseconds >= 1000) { second.Restart(); if (clock.GetPosition(out position, out counter) >= 0) lines.Say("clock", "played", position / (double)frequency, "counter", counter / 1e7, "padding", padding); }
        if (watch.Changed.WaitOne(5)) { var other = Id(Default(all)); if (other != null && other != id) { moved = true; break; } }
      }
      if (clock.GetPosition(out position, out counter) < 0 && hr >= 0) hr = -1; double here = Math.Min(written / rate, frequency > 0 ? position / (double)frequency : 0); if (hr >= 0 && !moved) here = written / rate; played += here;
      lines.Say(hr < 0 ? "lost" : moved ? "moved" : "closed", "id", id, "error", hr < 0 ? Hex(hr) : null, "played", here, "written", written / rate); if (hr >= 0 && !moved) Thread.Sleep(60); client.Stop(); Marshal.FreeCoTaskMem(format);
      // Everything that holds the old stream is let go at once where TONE_FREES says so. Else .NET does it whenever it next cleans up, and the stream stays at the old device until then.
      if (Environment.GetEnvironmentVariable("TONE_FREES") == "1") { foreach (var one in new[] { service, timing, held, made, device }) if (one != null && Marshal.IsComObject(one)) Marshal.FinalReleaseComObject(one); lines.Say("freed", "id", id); } else Marshal.ReleaseComObject(client);
      if (hr < 0 && once) return 3;
    }
    lines.Say("end", "played", played, "late", late); all.UnregisterEndpointNotificationCallback(watch); return 0;
  }

  // A silent stream at one device for some seconds, as a program has that stays open there; then everything of it is let go at once.
  static int Hold(string file, string id, double seconds) {
    var lines = new Lines(file); var all = (IEnumerator)new Enumerator(); IDevice device; object made = null, service = null; var kind = typeof(IClient).GUID; IntPtr format = IntPtr.Zero; uint size = 0, padding; int hr = all.GetDevice(id, out device); IClient client = null;
    if (hr >= 0) hr = device.Activate(ref kind, 23, IntPtr.Zero, out made); if (hr >= 0) { client = (IClient)made; hr = client.GetMixFormat(out format); } if (hr >= 0) hr = client.Initialize(0, 0, 3000000, 0, format, IntPtr.Zero); if (hr >= 0) hr = client.GetBufferSize(out size); kind = typeof(IRender).GUID; if (hr >= 0) hr = client.GetService(ref kind, out service);
    if (hr < 0) { lines.Say("refused", "error", Hex(hr)); return 1; } var render = (IRender)service; var clock = Stopwatch.StartNew(); bool started = false;
    while (clock.Elapsed.TotalSeconds < seconds && client.GetCurrentPadding(out padding) >= 0) { IntPtr data; if (size > padding && render.GetBuffer(size - padding, out data) >= 0) render.ReleaseBuffer(size - padding, 2); if (!started) { client.Start(); started = true; lines.Say("holds", "id", id); } Thread.Sleep(50); }
    client.Stop(); lines.Say("stopped"); foreach (var one in new[] { service, made, device }) Marshal.FinalReleaseComObject(one); lines.Say("letGo", "id", id); return 0;
  }

  // Hears the default output the way the Host does at a virtual machine (loopback, 0.1 s of buffer), from a program of its own, at the highest priority or (plain) at an ordinary one, as the Host's own thread has. What is lost here too was lost by Windows before anybody
  // could hear it. lost: the position of the sound jumped ahead; silent: nothing but zeros for 10 ms or more within the sound; told: what Windows itself says of a packet (1 discontinuity, 4 time wrong).
  static int Listen(string file, string stop, bool plain) {
    timeBeginPeriod(1); if (!plain) { Process.GetCurrentProcess().PriorityClass = ProcessPriorityClass.High; Thread.CurrentThread.Priority = ThreadPriority.Highest; }
    var lines = new Lines(file); var all = (IEnumerator)new Enumerator(); var device = Default(all); object made = null, service = null; var kind = typeof(IClient).GUID; IntPtr format = IntPtr.Zero; IClient client = null; int hr = device == null ? -1 : device.Activate(ref kind, 23, IntPtr.Zero, out made);
    if (hr >= 0) { client = (IClient)made; hr = client.GetMixFormat(out format); } if (hr >= 0) hr = client.Initialize(0, 0x20000, 1000000, 0, format, IntPtr.Zero); kind = typeof(ICapture).GUID; if (hr >= 0) hr = client.GetService(ref kind, out service); if (hr >= 0) hr = client.Start();
    if (hr < 0) { lines.Say("refused", "error", Hex(hr)); return 1; } var capture = (ICapture)service; var wave = (Wave)Marshal.PtrToStructure(format, typeof(Wave)); int channels = wave.Channels; double rate = wave.Rate; lines.Say("listens", "name", Name(device), "rate", wave.Rate, "bits", (int)wave.Bits);
    ulong next = 0; bool any = false, heard = false; long zeros = 0, frames = 0; var clock = Stopwatch.StartNew(); var second = Stopwatch.StartNew(); double last = 0, longest = 0; var samples = new float[0];
    for (int n = 1; n % 50 != 0 || !File.Exists(stop); n++) {
      Thread.Sleep(3); uint size; if ((hr = capture.GetNextPacketSize(out size)) < 0) break;
      while (size > 0) {
        IntPtr data; uint count, flags; ulong position, counter; if ((hr = capture.GetBuffer(out data, out count, out flags, out position, out counter)) < 0) break; double now = clock.Elapsed.TotalMilliseconds; if (any) longest = Math.Max(longest, now - last); last = now;
        if (any && position != next) lines.Say("lost", "ms", ((double)position - next) / rate * 1000, "position", position / rate, "counter", counter / 1e7); if (any && (flags & 5) != 0) lines.Say("told", "flags", flags, "position", position / rate, "ms", ((double)position - next) / rate * 1000);
        any = true; next = position + count; frames += count; if (samples.Length < count * channels) samples = new float[count * channels]; if ((flags & 2) == 0 && wave.Bits == 32) Marshal.Copy(data, samples, 0, (int)count * channels); else Array.Clear(samples, 0, samples.Length);
        for (int i = 0; i < count; i++) { bool zero = samples[i * channels] == 0 && (channels < 2 || samples[i * channels + 1] == 0); if (zero) zeros++; else { if (heard && zeros >= rate / 100) lines.Say("silent", "ms", zeros / rate * 1000, "position", (position + (ulong)i) / rate); zeros = 0; heard = true; } }
        if ((hr = capture.ReleaseBuffer(count)) < 0 || (hr = capture.GetNextPacketSize(out size)) < 0) break;
      }
      if (hr < 0) break; if (second.ElapsedMilliseconds >= 1000) { second.Restart(); lines.Say("second", "frames", frames, "longestWaitMs", longest); frames = 0; longest = 0; }
    }
    lines.Say("end", "error", hr < 0 ? Hex(hr) : null); client.Stop(); return 0;
  }

  static int Record(string file, string stop) {
    timeBeginPeriod(1); Process.GetCurrentProcess().PriorityClass = ProcessPriorityClass.High; Thread.CurrentThread.Priority = ThreadPriority.Highest;
    var all = (IEnumerator)new Enumerator(); var device = Default(all); object made = null, service = null; var kind = typeof(IClient).GUID; IntPtr format = IntPtr.Zero; IClient client = null; int hr = device == null ? -1 : device.Activate(ref kind, 23, IntPtr.Zero, out made);
    if (hr >= 0) { client = (IClient)made; hr = client.GetMixFormat(out format); } if (hr >= 0) hr = client.Initialize(0, 0x20000, 10000000, 0, format, IntPtr.Zero); kind = typeof(ICapture).GUID; if (hr >= 0) hr = client.GetService(ref kind, out service); if (hr >= 0) hr = client.Start();
    if (hr < 0) { Console.WriteLine(Lines.Row("error", Hex(hr)).Json); return 1; } var capture = (ICapture)service; var wave = (Wave)Marshal.PtrToStructure(format, typeof(Wave)); int channels = wave.Channels; double rate = wave.Rate; if (wave.Bits != 32) { Console.WriteLine(Lines.Row("error", "bits", "bits", (int)wave.Bits).Json); return 1; }
    bool any = false; ulong began = 0, next = 0; double from = 0; long written = 0; var holes = new List<object>(); var samples = new float[0]; var bytes = new byte[0];
    using (var f = new FileStream(file, FileMode.Create, FileAccess.Write, FileShare.Read, 1 << 20)) {
      for (int n = 1; hr >= 0 && (n % 50 != 0 || !File.Exists(stop)); n++) {
        Thread.Sleep(5); uint size; if ((hr = capture.GetNextPacketSize(out size)) < 0) break;
        while (size > 0) {
          IntPtr data; uint count, flags; ulong position, counter; if ((hr = capture.GetBuffer(out data, out count, out flags, out position, out counter)) < 0) break;
          if (!any) { any = true; began = counter; next = position; from = Lines.Now() - (Stopwatch.GetTimestamp() * 1e7 / Stopwatch.Frequency - counter) / 1e4; }
          // Nothing comes while no program plays, and after that the time goes on where it is. The two clocks run apart a little: only a jump of the position, or 20 ms, is a hole.
          long missing = (flags & 4) != 0 ? 0 : (long)Math.Round(((double)counter - began) * rate / 1e7) - written;
          if (missing > (position != next ? rate / 1000 : rate / 50)) { holes.Add(Lines.Row("at", written / rate * 1000, "ms", missing / rate * 1000, "jumped", position != next)); f.Write(new byte[missing * 2], 0, (int)missing * 2); written += missing; }
          next = position + count; if (samples.Length < count * channels) { samples = new float[count * channels]; bytes = new byte[count * 2]; } if ((flags & 2) == 0) Marshal.Copy(data, samples, 0, (int)count * channels); else Array.Clear(samples, 0, samples.Length);
          for (int i = 0; i < count; i++) { int v = (int)Math.Round(Math.Max(-1, Math.Min(1, samples[i * channels])) * 32767); bytes[i * 2] = (byte)v; bytes[i * 2 + 1] = (byte)(v >> 8); } f.Write(bytes, 0, (int)count * 2); written += count;
          if ((hr = capture.ReleaseBuffer(count)) < 0 || (hr = capture.GetNextPacketSize(out size)) < 0) break;
        }
      }
    }
    client.Stop(); Console.WriteLine(Lines.Row("from", from, "rate", rate, "samples", written, "name", Name(device), "holes", holes, "error", hr < 0 ? Hex(hr) : null).Json); return hr < 0 ? 1 : 0;
  }

  [DllImport("kernel32")] static extern bool GetSystemTimes(out long idle, out long kernel, out long user);
  static int Work(string[] names) {
    long idle, kernel, user; GetSystemTimes(out idle, out kernel, out user); var rows = new List<object>();
    for (int i = 1; i < names.Length; i++) foreach (var p in Process.GetProcessesByName(names[i])) try { rows.Add(Lines.Row("name", p.ProcessName, "pid", p.Id, "session", p.SessionId, "cpuMs", p.TotalProcessorTime.TotalMilliseconds, "handles", p.HandleCount, "threads", p.Threads.Count, "memory", p.PrivateMemorySize64)); } catch (Exception) { rows.Add(Lines.Row("name", p.ProcessName, "pid", p.Id, "refused", true)); }
    Console.WriteLine(Lines.Row("at", Lines.Now(), "busyMs", (kernel + user - idle) / 1e4, "allMs", (kernel + user) / 1e4, "processes", rows).Json); return 0;
  }
  static int Load(double seconds, int percent) {
    int threads = Environment.ProcessorCount, full = percent >= 100 ? threads : threads / 2; double part = percent >= 100 ? 1 : Math.Max(0, (percent / 100.0 * threads - full) / (threads - full)); timeBeginPeriod(1);
    Process.GetCurrentProcess().PriorityClass = ProcessPriorityClass.Normal; var all = new List<Thread>(); var began = Stopwatch.StartNew(); double sum = 0;
    for (int i = 0; i < threads; i++) { bool rests = i >= full; var t = new Thread(() => { double x = 1; while (began.Elapsed.TotalSeconds < seconds) { if (!rests) { for (int n = 0; n < 200000; n++) x = Math.Sqrt(x + n); continue; } var slice = Stopwatch.StartNew(); while (slice.Elapsed.TotalMilliseconds < 10 * part) for (int n = 0; n < 2000; n++) x = Math.Sqrt(x + n); int left = (int)Math.Round(10 - slice.Elapsed.TotalMilliseconds); if (left > 0) Thread.Sleep(left); } lock (all) sum += x; }); t.Start(); all.Add(t); } foreach (var t in all) t.Join(); return sum > 0 ? 0 : 1;
  }
  static int Main(string[] a) {
    try {
      if (a.Length == 1 && a[0] == "list") return List(); if (a.Length == 3 && a[0] == "watch") return WatchIt(a[1], a[2]); if (a.Length == 3 && a[0] == "turn") return Turn(a[1], a[2]); if (a.Length >= 3 && a[0] == "listen") return Listen(a[1], a[2], a.Length > 3); if (a.Length == 3 && a[0] == "record") return Record(a[1], a[2]); if (a.Length >= 2 && a[0] == "work") return Work(a); if (a.Length == 4 && a[0] == "hold") return Hold(a[1], a[2], double.Parse(a[3], CultureInfo.InvariantCulture));
      if (a.Length >= 4 && a[0] == "tone") return Tone(a[1], double.Parse(a[2], CultureInfo.InvariantCulture), double.Parse(a[3], CultureInfo.InvariantCulture), a.Length > 4 && a[4] == "once");
      if (a.Length == 3 && a[0] == "show") { int hr = ((IPolicy)new Policy()).SetEndpointVisibility(a[1], int.Parse(a[2])); Console.WriteLine(Lines.Row("at", Lines.Now(), "answer", Hex(hr)).Json); return hr < 0 ? 1 : 0; }
      if (a.Length == 5 && a[0] == "flap") return Flap(a[1], a[2] == "1", int.Parse(a[3]), int.Parse(a[4]));
      if (a.Length == 3 && a[0] == "load") return Load(double.Parse(a[1], CultureInfo.InvariantCulture), int.Parse(a[2]));
      if (a.Length == 3 && a[0] == "card") return Card(a[1], a[2] == "1"); if (a.Length == 2 && a[0] == "choose") return Choose(a[1]);
      Console.Error.WriteLine("list | watch | tone | record | work | show | flap | load | card | choose"); return 2;
    } catch (Exception error) { Console.Error.WriteLine(error); return 1; }
  }
}
