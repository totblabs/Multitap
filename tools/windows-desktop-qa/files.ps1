# Files for the tests of folders.ps1 and drops.ps1: made from a number, so that the same bytes can be asked for again, and
# whole trees compared by name, size, time and content.
Add-Type -TypeDefinition @'
using System; using System.Collections.Generic; using System.IO; using System.Security.Cryptography;
public static class ProbeFiles {
  public static void Fill(string path, long size, int seed) {
    Directory.CreateDirectory(Path.GetDirectoryName(path)); var random = new Random(seed); var block = new byte[1 << 20];
    using (var file = new FileStream(path, FileMode.Create)) for (long left = size; left > 0; left -= block.Length) { random.NextBytes(block); file.Write(block, 0, (int)Math.Min(left, block.Length)); }
  }
  public static string Hash(string path) { using (var sha = SHA256.Create()) using (var file = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete, 1 << 20)) return BitConverter.ToString(sha.ComputeHash(file)).Replace("-", "").Substring(0, 16); }
  // Every file below a folder: its path from there, size, time (to the second) and content.
  public static SortedDictionary<string, string> Tree(string root) {
    var all = new SortedDictionary<string, string>(StringComparer.Ordinal); var top = root.TrimEnd('\\');
    foreach (var path in Directory.GetFiles(top + "\\", "*", SearchOption.AllDirectories)) { var info = new FileInfo(path); all[path.Substring(top.Length + 1)] = info.Length + " " + info.LastWriteTimeUtc.ToString("yyyy-MM-dd HH:mm:ss") + " " + Hash(path); }
    foreach (var path in Directory.GetDirectories(top + "\\", "*", SearchOption.AllDirectories)) all[path.Substring(top.Length + 1) + "\\"] = "folder";
    return all;
  }
  public static string Differences(SortedDictionary<string, string> wanted, SortedDictionary<string, string> found) {
    var said = new List<string>();
    foreach (var row in wanted) { string is_; if (!found.TryGetValue(row.Key, out is_)) said.Add("missing: " + row.Key); else if (is_ != row.Value) said.Add(row.Key + ": " + row.Value + " became " + is_); }
    foreach (var row in found) if (!wanted.ContainsKey(row.Key)) said.Add("extra: " + row.Key);
    return said.Count == 0 ? "" : said.Count + " differences: " + string.Join("; ", said.GetRange(0, Math.Min(6, said.Count)).ToArray());
  }
  // A program at work until told to stop: new folders, files saved under another name and moved into place, then changed,
  // and old ones deleted. "<rounds> rounds, the longest step <ms> ms", or the step that failed.
  public static string Work(string root, string stop) {
    long longest = 0; int round = 0; var step = ""; var clock = new System.Diagnostics.Stopwatch();
    Action<string, Action> run = (name, action) => { step = name + " " + round; clock.Restart(); action(); longest = Math.Max(longest, clock.ElapsedMilliseconds); };
    try {
      for (; !File.Exists(stop); round++) {
        var folder = root + "\\" + round % 20; var name = folder + "\\" + round; var bytes = new byte[500 + round]; new Random(round).NextBytes(bytes);
        if (round < 20) run("folder", () => { if (Directory.Exists(folder)) throw new Exception("there already"); Directory.CreateDirectory(folder); });
        run("create", () => { using (var file = new FileStream(name + ".tmp", FileMode.CreateNew)) file.Write(bytes, 0, bytes.Length); });
        run("move", () => File.Move(name + ".tmp", name + ".dat"));
        run("append", () => { using (var file = new FileStream(name + ".dat", FileMode.Append)) file.Write(bytes, 0, 100); });
        run("read", () => { if (new FileInfo(name + ".dat").Length != bytes.Length + 100) throw new Exception("another length"); });
        if (round >= 40) run("delete", () => File.Delete(root + "\\" + (round - 40) % 20 + "\\" + (round - 40) + ".dat"));
      }
    } catch (Exception error) { return "failed at " + step + " after " + clock.ElapsedMilliseconds + " ms: " + error.GetBaseException().Message; }
    // What has to be there now: the last 40 files, whole, and nothing else.
    for (int i = Math.Max(0, round - 40); i < round; i++) {
      var bytes = new byte[500 + i]; new Random(i).NextBytes(bytes); var got = File.ReadAllBytes(root + "\\" + i % 20 + "\\" + i + ".dat"); bool same = got.Length == bytes.Length + 100;
      for (int n = 0; same && n < got.Length; n++) same = got[n] == bytes[n < bytes.Length ? n : n - bytes.Length]; if (!same) return "file " + i + " is another (" + got.Length + " bytes)";
    }
    int count = Directory.GetFiles(root, "*", SearchOption.AllDirectories).Length; if (count != Math.Min(round, 40)) return count + " files, not " + Math.Min(round, 40);
    return round + " rounds, the longest step " + longest + " ms";
  }
}
'@
$korean = -join [char[]](0xD55C, 0xAE00, 0x20, 0xD30C, 0xC77C)  # "Korean file", in Korean
$picture = [char]::ConvertFromUtf32(0x1F4C1)                     # a letter outside the first 65,536
# Explorer of Windows 11 gives the files the time they had; the one before (Server 2022, Windows 10) the time of the copy, as it writes
# the mark of a file from elsewhere into each.
$script:keepsTimes = [Environment]::OSVersion.Version.Build -ge 22000
function Read-Tree([string]$root, [bool]$times) { $tree = [ProbeFiles]::Tree($root); if (-not $times) { foreach ($key in @($tree.Keys)) { $tree[$key] = $tree[$key] -replace ' \d{4}-\d\d-\d\d \d\d:\d\d:\d\d ', ' ' } }; $tree }
function Times-Kept([string]$wanted, [string]$found) { if ([ProbeFiles]::Differences((Read-Tree $wanted $true), (Read-Tree $found $true))) { 'the time of the copy' } else { 'as they were' } }
function Same-Trees([string]$wanted, [string]$found) { $said = [ProbeFiles]::Differences([ProbeFiles]::Tree($wanted), [ProbeFiles]::Tree($found)); if ($said) { throw "$found is not $wanted`: $said" } }
