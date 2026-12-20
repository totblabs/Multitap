# A shared folder from one end to the other (run.ps1 -App ... -Devices folders): a folder of the PC, chosen in the stream as a
# person does, appears on the desktop as a drive through the real app, the server and the real Host. PC and desktop are
# one machine here, so every file can be looked at from both sides: $pc is the folder itself, $drive the drive.
$pc = 'C:\probe shared'; $made = 'C:\probe-made'; $script:drive = $null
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
function Same-Trees([string]$wanted, [string]$found) { $said = [ProbeFiles]::Differences([ProbeFiles]::Tree($wanted), [ProbeFiles]::Tree($found)); if ($said) { throw "$found is not $wanted`: $said" } }
function Find-Drive { [IO.DriveInfo]::GetDrives() | Where-Object { $_.IsReady -and $_.VolumeLabel -like 'probe shared*' } | Select-Object -First 1 }
function Wait-Drive([int]$seconds) { $at = Get-Date; $found = Wait-For 'the shared folder as a drive' $seconds { Find-Drive }; $script:drive = $found.RootDirectory.FullName.TrimEnd('\'); [int]((Get-Date) - $at).TotalMilliseconds }
function Must-Fail([string]$what, [scriptblock]$run) { try { $got = & $run } catch { return ($_.Exception.GetBaseException().GetType().Name) }; throw "$what worked: $got" }
function Rate([long]$bytes, [DateTime]$since) { [Math]::Round($bytes / 1MB / ((Get-Date) - $since).TotalSeconds, 1) }

# What an earlier version kept after a folder was chosen (FileDriveMemory). It may not share anything by itself.
function Remember-Folder {
  $sha = [Security.Cryptography.SHA256]::Create(); $key = -join ($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes("$origin`npve-60000")) | ForEach-Object { $_.ToString('x2') })
  $file = Join-Path (App-Data) "Client\drives\$($key.Substring(0, 32)).json"; New-Item -ItemType Directory -Force (Split-Path $file) | Out-Null
  [IO.File]::WriteAllText($file, (@{ server = $origin; desktop = 'pve-60000'; folders = @(@{ path = $pc; label = 'probe shared'; readOnly = $false }) } | ConvertTo-Json -Compress -Depth 4)); $file
}
function Make-Files {
  foreach ($root in $pc, $made) { if (Test-Path $root) { Remove-Item $root -Recurse -Force } }
  foreach ($root in @($pc, 1), @($made, 2)) {
    $n = $root[1] * 1000; foreach ($size in 0, 1, 511, 4095, 4096, 4097, 65536, 262143, 262144, 262145, 1048577, 12582912, 12582913) { [ProbeFiles]::Fill("$($root[0])\sizes\$size.bin", $size, $n++) }
    foreach ($name in "$korean.txt", "with space and (marks) & 100% #1.txt", "$picture.txt", ('long ' * 40 + '.txt'), '.hidden start', 'no ending', 'two.dots.tar.gz') { [ProbeFiles]::Fill("$($root[0])\names\$name", 2000 + $n, $n++) }
    foreach ($i in 1..400) { [ProbeFiles]::Fill("$($root[0])\many\$([Math]::Floor($i / 50))\file $i.dat", 37 * $i, $n++) }
    [ProbeFiles]::Fill("$($root[0])\deep\" + ('a\b\c\d\e\f\g\h\i\j\' * 2) + 'end.txt', 10, $n++); New-Item -ItemType Directory -Force "$($root[0])\empty\inside" | Out-Null
  }
  [ProbeFiles]::Fill("$pc\big.bin", 300MB, 7); [ProbeFiles]::Fill("$made-big.bin", 300MB, 8); "$(@(Get-ChildItem $pc -Recurse -File).Count) files"
}

# The toolbar (open for its hint at the first connection, folded later), "Shared folder", "Add folder", and Windows'
# own window to choose one.
# The bar is open at the first connection and folded later. What every press did is kept: toolbar.txt and a picture.
function Open-Toolbar {
  $script:presses = 0
  $null = Wait-For 'the toolbar' 20 {
    if (Find-Words $apps '^Shared folder$') { return 'open' }; $handle = Find-Words $apps 'click to open toolbar'; if (-not $handle) { return }
    $r = $handle.Current.BoundingRectangle; $null = Click-Words $apps 'click to open toolbar' 5; $at = [Windows.Forms.Cursor]::Position; $script:presses++; Save-Screen "toolbar-$($script:presses)"
    Add-Content (Join-Path $Out 'toolbar.txt') "$((Get-Date).ToString('HH:mm:ss.fff')) handle $([int]$r.X),$([int]$r.Y) $([int]$r.Width)x$([int]$r.Height), pointer $($at.X),$($at.Y), in front $([Probe.Over]::Front()), open $([bool](Find-Words $apps '^Shared folder$'))"; Start-Sleep 1
  }
}
function Share-Folder {
  Open-Toolbar; $null = Click-Words $apps '^Shared folder$' 10; $null = Click-Words $apps '^Add folder' 10
  $null = Wait-For 'the window to choose a folder' 15 { Find-Words $apps '^Select Folder$' }; Start-Sleep 1; [Probe.Keys]::Type($pc); Start-Sleep -Milliseconds 500; Save-Screen 'folder-chosen'; [Probe.Keys]::Press(13, 0); Start-Sleep 1
  if (Find-Words $apps '^Select Folder$') { $null = Click-Words $apps '^Select Folder$' 5 }; $script:chosen = Get-Date; $ms = Wait-Drive 30; Save-Screen 'folder-shared'; $ms
}
App-Step 'folderMake' { Make-Files } -Needed
App-Step 'folderRemember' { Remember-Folder } -Needed
App-Step 'folderConnect' { Open-Desktop } -Needed
App-Step 'folderNotByItself' { Start-Sleep 5; if (Find-Drive) { throw 'a folder nobody chose in this connection is shared' }; 'nothing shared' }
App-Step 'folderAppears' {
  $ms = Share-Folder; $d = New-Object IO.DriveInfo $script:drive; $disk = New-Object IO.DriveInfo 'C'
  if ([Math]::Abs($d.TotalFreeSpace - $disk.TotalFreeSpace) -gt 2GB) { throw "free: $($d.TotalFreeSpace), the PC has $($disk.TotalFreeSpace)" }
  [ordered]@{ afterMs = $ms; drive = $script:drive; label = $d.VolumeLabel; kind = "$($d.DriveType)"; format = $d.DriveFormat; freeGB = [int]($d.TotalFreeSpace / 1GB) }
} -Needed
App-Step 'folderRead' {
  $at = Get-Date; Same-Trees $pc $script:drive; $all = [int]((Get-Date) - $at).TotalMilliseconds
  $at = Get-Date; $null = [ProbeFiles]::Hash("$script:drive\big.bin"); [ordered]@{ treeMs = $all; bigMBs = Rate 300MB $at }
}
App-Step 'folderWrite' {
  $at = Get-Date; $null = robocopy $made "$script:drive\copied" /E /COPY:DAT /DCOPY:DAT /MT:8 /R:0 /NP /NFL /NDL; if ($LASTEXITCODE -ge 8) { throw "robocopy $LASTEXITCODE" }; $tree = [int]((Get-Date) - $at).TotalMilliseconds
  Same-Trees $made "$pc\copied"; Same-Trees $made "$script:drive\copied"
  $at = Get-Date; Copy-Item "$made-big.bin" "$script:drive\big-copied.bin"; $rate = Rate 300MB $at; if ([ProbeFiles]::Hash("$made-big.bin") -ne [ProbeFiles]::Hash("$pc\big-copied.bin")) { throw 'the big copy differs' }
  [ordered]@{ treeMs = $tree; bigMBs = $rate }
}
# What programs do with a document: each line leaves the same bytes on both sides.
App-Step 'folderEdit' {
  $there = "$script:drive\edit"; $here = "$pc\edit"; $null = New-Item -ItemType Directory $there; $said = [ordered]@{}; $text = New-Object Text.UTF8Encoding $false
  function Both([string]$name, [string]$wanted) { foreach ($side in $here, $there) { $got = [IO.File]::ReadAllText("$side\$name"); if ($got -cne $wanted) { throw "$side\$name holds `"$got`", not `"$wanted`"" } } }
  [IO.File]::WriteAllText("$there\a.txt", 'first and long', $text); Both 'a.txt' 'first and long'
  [IO.File]::WriteAllText("$there\a.txt", 'shorter', $text); Both 'a.txt' 'shorter'
  [IO.File]::AppendAllText("$there\a.txt", ' and more', $text); Both 'a.txt' 'shorter and more'
  # As Word saves: a new file takes the old one's place, the old one stays under another name for a moment.
  [IO.File]::WriteAllText("$there\~new.tmp", 'saved by a program', $text); $said.replace = try { [IO.File]::Replace("$there\~new.tmp", "$there\a.txt", "$there\a.bak"); 'ok' } catch { $_.Exception.GetBaseException().Message }
  if ($said.replace -eq 'ok') { Both 'a.txt' 'saved by a program'; Both 'a.bak' 'shorter and more' } else { throw "a program cannot save its document: $($said.replace)" }
  $null = & cmd.exe /c "move /y `"$there\a.bak`" `"$there\a.txt`" 2>&1"; Both 'a.txt' 'shorter and more'; if (Test-Path "$here\a.bak") { throw 'moved, and still there' }
  $file = [IO.File]::Open("$there\middle.bin", 'Create', 'ReadWrite'); try {
    $file.SetLength(1000000); $file.Position = 500000; $file.Write([byte[]](1, 2, 3), 0, 3); $file.Flush($true); $file.Position = 499999; $five = New-Object byte[] 5; $null = $file.Read($five, 0, 5); if ("$five" -ne '0 1 2 3 0') { throw "in the middle: $five" }
    $said.locked = Must-Fail 'opening a file another program keeps for itself' { $other = [IO.File]::Open("$there\middle.bin", 'Open', 'ReadWrite', 'None'); $other.Dispose(); 'opened' }
  } finally { $file.Dispose() }
  if ((Get-Item "$here\middle.bin").Length -ne 1000000) { throw 'the length is another' }
  $null = New-Item -ItemType Directory "$there\one\two"; [IO.File]::WriteAllText("$there\one\two\x.txt", 'x'); Rename-Item "$there\one" 'uno'; Both 'uno\two\x.txt' 'x'
  $said.notEmpty = Must-Fail 'removing a folder that holds files' { [IO.Directory]::Delete("$there\uno"); 'gone' }
  Remove-Item "$there\uno" -Recurse -Force; if (Test-Path "$here\uno") { throw 'removed, and still there' }
  Set-ItemProperty "$here\a.txt" IsReadOnly $true; $said.readOnlyFile = Must-Fail 'writing a read-only file' { [IO.File]::WriteAllText("$there\a.txt", 'no'); 'written' }; Set-ItemProperty "$here\a.txt" IsReadOnly $false
  $said.absent = Must-Fail 'reading what is not there' { [IO.File]::ReadAllText("$there\nothing.txt") }; $said
}
# Only the capital letters of a name change: in Explorer, in a command window and in a program, and a folder's too.
App-Step 'folderCase' {
  $there = "$script:drive\case"; $here = "$pc\case"; $null = New-Item -ItemType Directory $there; $said = [ordered]@{}
  $ways = [ordered]@{ powershell = { Rename-Item "$there\powershell.txt" 'PowerShell.TXT' }; cmd = { & cmd.exe /c "ren `"$there\cmd.txt`" Cmd.TXT 2>&1" }; move = { [IO.File]::Move("$there\move.txt", "$there\Move.TXT") }; folder = { & cmd.exe /c "ren `"$there\folder.txt`" Folder.TXT 2>&1" } }
  foreach ($way in $ways.Keys) {
    if ($way -eq 'folder') { $null = New-Item -ItemType Directory "$there\$way.txt" } else { [IO.File]::WriteAllText("$there\$way.txt", $way) }
    $error_ = try { "$(& $ways[$way])" } catch { $_.Exception.GetBaseException().Message }; $said[$way] = "$((Get-ChildItem $here -Filter "$way.txt").Name) / $((Get-ChildItem $there -Filter "$way.txt").Name) $error_".Trim()
  }
  foreach ($way in $ways.Keys) { if ($said[$way] -cnotmatch '^[A-Z]\w+\.TXT / [A-Z]\w+\.TXT$') { throw "a name keeps its letters: $($said | ConvertTo-Json -Compress)" } }; $said
}
# The same steps on the disk and on the drive: a name that was used a moment ago comes back in other letters.
App-Step 'folderNames' {
  $said = [ordered]@{}
  foreach ($side in @('disk', $made), @('drive', $script:drive)) {
    $there = "$($side[1])\names again"; $null = New-Item -ItemType Directory $there
    [IO.File]::WriteAllText("$there\a.txt", 'one'); [IO.File]::WriteAllText("$there\~new.tmp", 'two'); [IO.File]::Replace("$there\~new.tmp", "$there\a.txt", "$there\a.bak"); $null = & cmd.exe /c "move /y `"$there\a.bak`" `"$there\a.txt`" 2>&1"
    Rename-Item "$there\a.txt" 'A.TXT'; $said[$side[0]] = (Get-ChildItem $there).Name -join ', '
  }
  # What is really on the PC, the names Windows made for old programs, and the drive's list when every cache is over.
  $said.pc = (Get-ChildItem "$pc\names again").Name -join ', '; $said.short = ((& cmd.exe /c "dir /x `"$pc\names again`"") | Where-Object { $_ -match 'TXT' }) -join ' / '
  if ($said.disk -cne $said.drive) { Start-Sleep 3; $said.later = (Get-ChildItem "$($script:drive)\names again").Name -join ', ' }
  if ($said.disk -cne $said.drive) { throw "the drive keeps other names: $($said | ConvertTo-Json -Compress)" }; $said
}
# A window that shows a folder hears what changes in it, also while a program has the folder open by other letters.
App-Step 'folderWatch' {
  $null = New-Item -ItemType Directory "$pc\Watch Here\Sub"; $there = "$script:drive\Watch Here"
  $holder = Start-Process ping.exe -ArgumentList '-n', '60', '127.0.0.1' -WorkingDirectory "$($script:drive)\WATCH here\SUB" -WindowStyle Hidden -PassThru; Start-Sleep 1; $null = Get-ChildItem $there
  $watch = New-Object IO.FileSystemWatcher "$there\Sub"; $watch.EnableRaisingEvents = $true
  try {
    foreach ($kind in 'Created', 'Deleted', 'Renamed') { $null = Register-ObjectEvent $watch $kind -SourceIdentifier "folder$kind" }
    [IO.File]::WriteAllText("$there\Sub\one.txt", 'x'); Start-Sleep -Milliseconds 300; $null = & cmd.exe /c "ren `"$there\Sub\one.txt`" ONE.txt 2>&1"; Start-Sleep -Milliseconds 300; Remove-Item "$there\Sub\one.txt"; Start-Sleep 2
    $heard = @(Get-Event | Where-Object SourceIdentifier -like 'folder*' | ForEach-Object { "$($_.SourceIdentifier.Substring(6)) $($_.SourceEventArgs.Name)" }) -join ', '
  } finally { $watch.Dispose(); Get-EventSubscriber | Where-Object SourceIdentifier -like 'folder*' | Unregister-Event; if (-not $holder.HasExited) { Stop-Process -Id $holder.Id -Force } }
  if ($heard -cnotmatch 'Created one\.txt' -or $heard -cnotmatch 'Renamed ONE\.txt' -or $heard -cnotmatch 'Deleted ONE\.txt') { throw "the window misses changes: $heard" }; $heard
}
# How long one operation takes: the average of 60, each on a file or folder of its own.
App-Step 'folderSmall' {
  $there = "$script:drive\small"; $null = New-Item -ItemType Directory $there; $said = [ordered]@{}; $bytes = New-Object byte[] 3000
  $ways = [ordered]@{
    absent = { param($n) [IO.File]::Exists("$there\no$n") }; create = { param($n) [IO.File]::Open("$there\c$n", 'CreateNew').Dispose() }; write = { param($n) [IO.File]::WriteAllBytes("$there\w$n", $bytes) }
    overwrite = { param($n) [IO.File]::WriteAllBytes("$there\w$n", $bytes) }; read = { param($n) [IO.File]::ReadAllBytes("$there\w$n") }; time = { param($n) [IO.File]::SetLastWriteTime("$there\w$n", '2020-01-02') }
    rename = { param($n) [IO.File]::Move("$there\w$n", "$there\r$n") }; folder = { param($n) [IO.Directory]::CreateDirectory("$there\d$n") }; list = { param($n) [IO.Directory]::GetFiles("$there\d$n") }; delete = { param($n) [IO.File]::Delete("$there\r$n") }
  }
  foreach ($way in $ways.Keys) { $at = [Diagnostics.Stopwatch]::StartNew(); foreach ($n in 1..60) { $null = & $ways[$way] $n }; $said["$($way)Ms"] = [Math]::Round($at.Elapsed.TotalMilliseconds / 60, 1) }
  $at = [Diagnostics.Stopwatch]::StartNew(); foreach ($n in 1..60) { [IO.File]::WriteAllBytes("$made\w$n", $bytes) }; $said.writeOnDiskMs = [Math]::Round($at.Elapsed.TotalMilliseconds / 60, 1); $said
}
# Programs that open, lock, rename and delete a lot.
App-Step 'folderPrograms' {
  $said = [ordered]@{}; $work = "$script:drive\programs"; $null = New-Item -ItemType Directory $work
  $at = Get-Date; Compress-Archive "$made\many\*" "$work\many.zip"; Expand-Archive "$work\many.zip" "$work\out"; $said.zipMs = [int]((Get-Date) - $at).TotalMilliseconds
  $wanted = @(Get-ChildItem "$made\many" -Recurse -File | ForEach-Object { [ProbeFiles]::Hash($_.FullName) } | Sort-Object) -join ' '; $got = @(Get-ChildItem "$pc\programs\out" -Recurse -File | ForEach-Object { [ProbeFiles]::Hash($_.FullName) } | Sort-Object) -join ' '; if ($wanted -ne $got) { throw 'what came out of the archive differs' }
  if (Get-Command git.exe -ErrorAction SilentlyContinue) {
    $at = Get-Date; $log = & cmd.exe /c "git init -q `"$work\repository`" 2>&1 && cd /d `"$work\repository`" && robocopy `"$made\many`" . /E >nul & git config core.autocrlf false && git -c safe.directory=* add -A 2>&1 && git -c safe.directory=* -c user.name=probe -c user.email=probe@localhost commit -q -m probe 2>&1 && git -c safe.directory=* fsck 2>&1 && git -c safe.directory=* status --porcelain 2>&1"
    $count = @(& git.exe -c safe.directory=* -C "$pc\programs\repository" ls-tree -r --name-only HEAD).Count; $said.git = "$count files in $([int]((Get-Date) - $at).TotalMilliseconds) ms"; if ($count -ne 400) { throw "git: $count files; $($log -join ' / ')" }
  }
  $said
}
# The PC changes a file: the desktop sees it.
App-Step 'folderSeen' {
  $said = [ordered]@{}; [IO.File]::WriteAllText("$pc\seen.txt", 'AAAA'); $at = Get-Date; $null = Wait-For 'a new file' 15 { Test-Path "$script:drive\seen.txt" }; $said.newMs = [int]((Get-Date) - $at).TotalMilliseconds
  if ([IO.File]::ReadAllText("$script:drive\seen.txt") -ne 'AAAA') { throw 'another content' }
  [IO.File]::WriteAllText("$pc\seen.txt", 'BBBB'); $at = Get-Date; $null = Wait-For 'the new content' 15 { [IO.File]::ReadAllText("$script:drive\seen.txt") -eq 'BBBB' }; $said.changedMs = [int]((Get-Date) - $at).TotalMilliseconds
  Remove-Item "$pc\seen.txt"; $at = Get-Date; $null = Wait-For 'the end of the file' 15 { -not (Test-Path "$script:drive\seen.txt") }; $said.goneMs = [int]((Get-Date) - $at).TotalMilliseconds; $said
}
# A link in the folder leads out of it: the desktop must not come out.
App-Step 'folderOutside' {
  $null = New-Item -ItemType Junction "$pc\way out" -Value 'C:\Windows\System32\drivers\etc'; $null = New-Item -ItemType SymbolicLink "$pc\link.txt" -Value 'C:\Windows\System32\drivers\etc\hosts'
  Start-Sleep 2; $said = [ordered]@{ listed = @(Get-ChildItem $script:drive | Where-Object { $_.Name -in 'way out', 'link.txt' }).Count }
  $said.junction = Must-Fail 'reading through a junction' { [IO.File]::ReadAllText("$script:drive\way out\hosts") }; $said.symbolic = Must-Fail 'reading a symbolic link' { [IO.File]::ReadAllText("$script:drive\link.txt") }
  $said.writing = Must-Fail 'writing through a junction' { [IO.File]::WriteAllText("$script:drive\way out\probe.txt", 'x'); 'written' }; if (Test-Path 'C:\Windows\System32\drivers\etc\probe.txt') { throw 'written outside the folder' }
  (Get-Item "$pc\way out").Delete(); (Get-Item "$pc\link.txt").Delete(); $said
}
# A big copy while the connection is lost for a moment: it goes on, the drive stays, and the file is whole.
function Copy-Over([string]$way) {
  $id = (Server-State).sessions[0].id; $target = "cut-$way.bin"
  $job = Start-Job { param($from, $to) try { [IO.File]::Copy($from, $to); 'copied' } catch { "refused: $($_.Exception.GetBaseException().Message)" } } -ArgumentList "$made-big.bin", "$script:drive\$target"
  $null = Wait-For 'the copy to begin' 30 { (Test-Path "$pc\$target") -and (Get-Item "$pc\$target").Length -gt 0 }; Start-Sleep -Milliseconds 300; $at = Get-Date; $null = Invoke-RestMethod -Method Post "$control/$way"
  $null = Wait-Job $job -Timeout 180; if ($job.State -eq 'Running') { throw 'the copy stands still' }; $said = [ordered]@{ copy = (Receive-Job $job); copyMs = [int]((Get-Date) - $at).TotalMilliseconds }; Remove-Job $job
  $whole = (Test-Path "$pc\$target") -and [ProbeFiles]::Hash("$pc\$target") -eq [ProbeFiles]::Hash("$made-big.bin"); if ($said.copy -eq 'copied' -and -not $whole) { throw 'the copy says it is done, and the file is another' }
  $null = Wait-For 'the folder again' 60 { $d = Find-Drive; if ($d) { $script:drive = $d.RootDirectory.FullName.TrimEnd('\'); [IO.File]::WriteAllText("$script:drive\after-$way.txt", 'works'); [IO.File]::ReadAllText("$pc\after-$way.txt") -eq 'works' } }; $said.againMs = [int]((Get-Date) - $at).TotalMilliseconds; $said.drive = $script:drive
  $said.sameConnection = [bool]((Server-State).sessions | Where-Object { $_.attached -and $_.ready -and $_.id -eq $id }); if ($said.copy -ne 'copied') { $said.left = if (Test-Path "$pc\$target") { (Get-Item "$pc\$target").Length } else { 'nothing' }; throw "the copy ended with the connection: $($said | ConvertTo-Json -Compress)" }; $said
}
# A program that creates, moves, changes and deletes small files while the connection is lost six times.
App-Step 'folderCutWork' {
  $null = New-Item -ItemType Directory "$script:drive\work"; $stop = "$made-stop"; if (Test-Path $stop) { Remove-Item $stop }; $run = [PowerShell]::Create().AddScript('param($a, $b) [ProbeFiles]::Work($a, $b)').AddArgument("$script:drive\work").AddArgument($stop); $going = $run.BeginInvoke()
  $said = [ordered]@{}; try { Start-Sleep 2; foreach ($n in 1..6) { $null = Invoke-RestMethod -Method Post "$control/$(if ($n % 2) { 'cut' } else { 'cut-host' })"; Start-Sleep -Milliseconds (4000 + 700 * $n) } } finally { [IO.File]::WriteAllText($stop, 'stop') }
  if (-not $going.AsyncWaitHandle.WaitOne(90000)) { throw 'the program stands still' }; $said.work = "$($run.EndInvoke($going))"; if ($said.work -notmatch '^\d+ rounds') { throw "the program ended with the connection: $($said.work)" }; $said
}
App-Step 'folderCut' { Copy-Over 'cut' }
App-Step 'folderCutHost' { Copy-Over 'cut-host' }
App-Step 'folderRestart' { Copy-Over 'restart' }
App-Step 'folderClose' { Close-Desktop; $at = Get-Date; $null = Wait-For 'the end of the drive' 20 { -not (Find-Drive) }; [int]((Get-Date) - $at).TotalMilliseconds }
App-Step 'folderAgain' { $opened = Open-Desktop; Start-Sleep 3; if (Find-Drive) { throw 'the folder is shared before anybody chose it' }; $ms = Share-Folder; if ([ProbeFiles]::Hash("$script:drive\big.bin") -ne [ProbeFiles]::Hash("$pc\big.bin")) { throw 'the big file differs' }; [ordered]@{ readyMs = $opened.readyMs; driveMs = $ms } }
App-Step 'folderEnd' { Close-Desktop; $rows = @(Host-Rows $began 247); ($rows | ForEach-Object { "$($_.values.stage)/$($_.values.error)" }) -join ' ' }
