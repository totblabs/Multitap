# A shared folder from one end to the other (run.ps1 -App ... -Devices folders): a folder of the PC, chosen in the stream as a
# person does, appears on the desktop as a drive through the real app, the server and the real Host. PC and desktop are
# one machine here, so every file can be looked at from both sides: $pc is the folder itself, $drive the drive.
$pc = 'C:\probe shared'; $made = 'C:\probe-made'; $script:drive = $null
. (Join-Path $here 'files.ps1')
function Find-Drive([string]$name = 'probe shared') { [IO.DriveInfo]::GetDrives() | Where-Object { $_.IsReady -and $_.VolumeLabel -like "$name*" } | Select-Object -First 1 }
function Wait-Drive([int]$seconds, [string]$name = 'probe shared') { $at = Get-Date; $found = Wait-For 'the shared folder as a drive' $seconds { Find-Drive $name }; $script:drive = $found.RootDirectory.FullName.TrimEnd('\'); [int]((Get-Date) - $at).TotalMilliseconds }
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
function Share-Folder([string]$folder = $pc) {
  if (-not (Find-Words $apps '^Add folder')) { Open-Toolbar; $null = Click-Words $apps '^Shared folder$' 10 }; $null = Click-Words $apps '^Add folder' 10
  $null = Wait-For 'the window to choose a folder' 15 { Find-Words $apps '^Select Folder$' }; Start-Sleep 1; [Probe.Keys]::Type($folder); Start-Sleep -Milliseconds 500; Save-Screen 'folder-chosen'; [Probe.Keys]::Press(13, 0); Start-Sleep 1
  if (Find-Words $apps '^Select Folder$') { $null = Click-Words $apps '^Select Folder$' 5 }; $script:chosen = Get-Date; $ms = Wait-Drive 30 (Split-Path $folder -Leaf); Save-Screen 'folder-shared'; $ms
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
  # A program that deletes does not wait for the PC: gone on the drive at once, on the PC a moment later.
  Remove-Item "$there\uno" -Recurse -Force; if (Test-Path "$there\uno") { throw 'removed, and still there' }; $null = Wait-For 'the end of a folder on the PC' 5 { -not (Test-Path "$here\uno") }
  Set-ItemProperty "$here\a.txt" IsReadOnly $true; $said.readOnlyFile = Must-Fail 'writing a read-only file' { [IO.File]::WriteAllText("$there\a.txt", 'no'); 'written' }; Set-ItemProperty "$here\a.txt" IsReadOnly $false
  # A program on the PC has the file open: the desktop hears that it is in use (error 32), and nothing is lost. Closed there, it goes.
  [IO.File]::WriteAllText("$there\held.txt", 'held'); $file = [IO.File]::Open("$here\held.txt", 'Open', 'Read', 'Read')
  try { $said.openOnPc = try { [IO.File]::Delete("$there\held.txt"); 'deleted' } catch { '{0:x8}' -f $_.Exception.GetBaseException().HResult } } finally { $file.Dispose() }
  if ($said.openOnPc -ne '80070020') { throw "deleting a file that is open on the PC: $($said.openOnPc)" }; Both 'held.txt' 'held'
  # It has the file open to write it: here it opens for reading only, and a program that wants to write hears so at once. Closed there, it opens for two at a time.
  $file = [IO.File]::Open("$here\held.txt", 'Open', 'ReadWrite', 'Read')
  try {
    $said.writtenOnPc = try { [IO.File]::Open("$there\held.txt", 'Open', 'ReadWrite', 'ReadWrite').Dispose(); 'opened' } catch { '{0:x8}' -f $_.Exception.GetBaseException().HResult }
    $reader = [IO.File]::Open("$there\held.txt", 'Open', 'Read', 'ReadWrite'); try { if ($reader.ReadByte() -ne 104) { throw 'another content' } } finally { $reader.Dispose() }
  } finally { $file.Dispose() }
  if ($said.writtenOnPc -ne '80070020') { throw "opening a file for writing that a program on the PC writes: $($said.writtenOnPc)" }
  $one = [IO.File]::Open("$there\held.txt", 'Open', 'ReadWrite', 'ReadWrite'); try { $two = [IO.File]::Open("$there\held.txt", 'Open', 'ReadWrite', 'ReadWrite'); $two.WriteByte(72); $two.Dispose(); $one.Position = 4; $one.WriteByte(33) } finally { $one.Dispose() }; Both 'held.txt' 'Held!'
  [IO.File]::Delete("$there\held.txt"); if (Test-Path "$there\held.txt") { throw 'deleted, and still there' }; $null = Wait-For 'the end of a file on the PC' 5 { -not (Test-Path "$here\held.txt") }
  $said.absent = Must-Fail 'reading what is not there' { [IO.File]::ReadAllText("$there\nothing.txt") }; $said
}
# Marks and times are the file's own on both sides: what the PC hides the drive hides (Word's owner file, the recycle bin), a
# read-only file goes once its mark is cleared, and a folder copied a second time has nothing left to copy.
App-Step 'folderMarks' {
  $there = "$script:drive\marks"; $here = "$pc\marks"; $null = New-Item -ItemType Directory $there; $said = [ordered]@{}
  function Marks([string]$name) { $both = foreach ($side in $here, $there) { '{0:x}' -f ([int][IO.File]::GetAttributes("$side\$name") -band 0x37) }; $both -join '/' }
  function Must-Be([string]$what, [string]$got, [string]$wanted) { if ($got -cne $wanted) { throw "$what is $got, not $wanted" }; $got }
  foreach ($one in @('~$report.docx', 'Hidden, Archive'), @('locked.txt', 'ReadOnly, Archive'), @('plain.txt', 'Archive')) { [IO.File]::WriteAllText("$here\$($one[0])", 'x'); [IO.File]::SetAttributes("$here\$($one[0])", $one[1]) }
  $null = New-Item -ItemType Directory "$here\`$RECYCLE.BIN"; [IO.File]::SetAttributes("$here\`$RECYCLE.BIN", 'Hidden, System'); Start-Sleep 2
  $said.fromPc = Must-Be 'what the drive shows' (('~$report.docx', '$RECYCLE.BIN', 'locked.txt', 'plain.txt' | ForEach-Object { Marks $_ }) -join ' ') '22/22 16/16 21/21 20/20'
  $said.listed = Must-Be 'a folder without its hidden files' ((Get-ChildItem $there).Name -join ', ') 'locked.txt, plain.txt'
  # An online-only file as far as any program can make one (attrib +o): the drive shows it with both marks of one. What Explorer then leaves unread only a real OneDrive folder shows.
  [IO.File]::WriteAllText("$here\online.txt", 'x'); $null = & attrib.exe +o "$here\online.txt"; Start-Sleep 2; $said.online = Must-Be 'an online-only file' ('{0:x}' -f [int][IO.File]::GetAttributes("$there\online.txt")) '401020'
  # A copy of it on the desktop has its contents, and says so.
  Copy-Item "$there\online.txt" "$made\online copy.txt"; $said.onlineCopy = Must-Be 'a copy of an online-only file' ('{0:x}' -f [int][IO.File]::GetAttributes("$made\online copy.txt")) '20'; [IO.File]::Delete("$here\online.txt")
  # The drive itself takes the marks of a whole disk (robocopy D:\ to it gives them) and keeps its own.
  $said.top = Must-Be 'marks for the drive itself' "$(try { [IO.File]::SetAttributes("$script:drive\", 'Hidden, System, Directory'); 'taken' } catch { $_.Exception.GetBaseException().Message }) $('{0:x}' -f ([int][IO.File]::GetAttributes("$script:drive\") -band 0x37))" 'taken 10'
  # Set on the drive: marks, and both times to 100 ns.
  [IO.File]::WriteAllText("$there\mine.txt", 'x'); $null = New-Item -ItemType Directory "$there\private"; $null = & attrib.exe +h +r "$there\mine.txt"; $null = & attrib.exe +h "$there\private"
  $said.fromDesktop = Must-Be 'what the PC has' "$(Marks 'mine.txt') $(Marks 'private')" '23/23 12/12'
  [IO.File]::SetCreationTimeUtc("$there\plain.txt", (New-Object DateTime 637000000012345678, ([DateTimeKind]::Utc))); [IO.File]::SetLastWriteTimeUtc("$there\plain.txt", (New-Object DateTime 637100000087654321, ([DateTimeKind]::Utc)))
  foreach ($side in $here, $there) { $said.times = Must-Be "a time of $side" "$([IO.File]::GetCreationTimeUtc("$side\plain.txt").Ticks) $([IO.File]::GetLastWriteTimeUtc("$side\plain.txt").Ticks)" '637000000012345678 637100000087654321' }
  $said.locked = Must-Fail 'deleting a read-only file' { [IO.File]::Delete("$there\locked.txt"); 'deleted' }; $null = & attrib.exe -r "$there\locked.txt"; [IO.File]::Delete("$there\locked.txt"); $null = Wait-For 'the end of a file on the PC' 5 { -not (Test-Path "$here\locked.txt") }
  # Copied with a read-only and a hidden file among them; the second time nothing is left to do (robocopy says 0).
  $null = robocopy "$made\many\0" "$made\marks" /NP /NFL /NDL; [IO.File]::SetAttributes("$made\marks\file 1.dat", 'ReadOnly, Archive'); [IO.File]::SetAttributes("$made\marks\file 2.dat", 'Hidden, Archive')
  foreach ($round in 1, 2) { $at = Get-Date; $null = robocopy "$made\marks" "$there\twice" /E /COPY:DAT /R:0 /NP /NFL /NDL; $code = $LASTEXITCODE; $said["robocopy$round"] = "$code after $([int]((Get-Date) - $at).TotalMilliseconds) ms"; if ($code -ne 2 - $round) { throw "robocopy, time $($round): $code" } }
  $said.copied = Must-Be 'what was copied' "$(Marks 'twice\file 1.dat') $(Marks 'twice\file 2.dat')" '21/21 22/22'; $said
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
    $heard = @(Get-Event | Where-Object SourceIdentifier -like 'folder*' | Sort-Object EventIdentifier | ForEach-Object { "$($_.SourceIdentifier.Substring(6)) $($_.SourceEventArgs.Name)" }) -join ', '
  } finally { $watch.Dispose(); Get-EventSubscriber | Where-Object SourceIdentifier -like 'folder*' | Unregister-Event; if (-not $holder.HasExited) { Stop-Process -Id $holder.Id -Force } }
  if ($heard -cnotmatch 'Created one\.txt' -or $heard -cnotmatch 'Renamed ONE\.txt' -or $heard -cnotmatch 'Deleted ONE\.txt') { throw "the window misses changes: $heard" }; $heard
}
# An Explorer window of a shared folder stands open: what the PC adds, renames and deletes there appears in it by itself. The names are read
# from the window; nobody lists the folder again or presses F5. The same in the window of the drive itself. A watcher beside the first window
# hears every change once, also the desktop's own, which Windows tells by itself.
# PowerShell keeps each notice by a pool thread of its own, so two that come together may lie in its list the wrong way round (1 pair of 1500
# without any Multitap; 53170044907): their numbers say the order.
if ($hostVersion -ge [version]'1.1.110') { . (Join-Path $here 'explorer.ps1'); App-Step 'folderShown' {
  $inner = "$script:drive\shown here"; $null = New-Item -ItemType Directory "$pc\shown here"; [IO.File]::WriteAllText("$pc\shown here\stays.txt", 'x'); $said = [ordered]@{}
  $items = New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::ControlTypeProperty), ([Windows.Automation.ControlType]::ListItem)
  # How long until the window has all of these names and none of those (Explorer may leave out the ending). The window is as high as the
  # screen, so that no row lies out of view.
  function Shows([string]$what, [string[]]$with, [string[]]$without) {
    $at = Get-Date
    while ($true) {
      $names = try { @([Windows.Automation.AutomationElement]::FromHandle($window).FindAll([Windows.Automation.TreeScope]::Descendants, $items) | ForEach-Object { $_.Current.Name -replace '\.txt$' }) } catch { }; $ms = [int]((Get-Date) - $at).TotalMilliseconds
      if (-not ($with | Where-Object { $_ -notin $names }) -and -not ($without | Where-Object { $_ -in $names })) { return $ms }
      if ($ms -gt 10000) { throw "$what is not shown after $ms ms; the window has: $($names -join ', ')" }; Start-Sleep -Milliseconds 100
    }
  }
  $watch = New-Object IO.FileSystemWatcher $inner; $watch.EnableRaisingEvents = $true
  try {
    foreach ($kind in 'Created', 'Deleted', 'Renamed') { $null = Register-ObjectEvent $watch $kind -SourceIdentifier "shown$kind" }
    foreach ($place in @('inside', "$pc\shown here", $inner, 'stays'), @('top', $pc, "$script:drive\", 'shown here')) {
      $side = $place[1]; $stays = $place[3]; $window = Open-Folder $place[2] 40 0 900 ([ProbeDrag]::Height - 60)
      try {
        $null = Shows 'the folder' $stays @(); $new = [ordered]@{}
        [IO.File]::WriteAllText("$side\added.txt", 'x'); $new.addedMs = Shows 'a new file' $stays, 'added' @(); if ([IO.File]::ReadAllText((Join-Path $place[2] 'added.txt')) -ne 'x') { throw 'a file is shown and holds something else' }
        [IO.File]::Move("$side\added.txt", "$side\renamed.txt"); $new.renamedMs = Shows 'a new name' $stays, 'renamed' 'added'
        [IO.File]::Delete("$side\renamed.txt"); $new.deletedMs = Shows 'the end of a file' $stays 'renamed'; $said[$place[0]] = $new
      } finally { Save-Screen "folder-shown-$($place[0])"; foreach ($w in @($shell.Windows())) { if ([IntPtr][long]$w.HWND -eq $window) { $w.Quit() } } }
    }
    [IO.File]::WriteAllText("$inner\own.txt", 'x'); [IO.File]::Move("$inner\own.txt", "$inner\other.txt"); [IO.File]::Delete("$inner\other.txt"); Start-Sleep 5
    $said.heard = @(Get-Event | Where-Object SourceIdentifier -like 'shown*' | Sort-Object EventIdentifier | ForEach-Object { "$($_.SourceIdentifier.Substring(5)) $($_.SourceEventArgs.Name)" }) -join ', '
  } finally { $watch.Dispose(); Get-EventSubscriber | Where-Object SourceIdentifier -like 'shown*' | Unregister-Event }
  if ($said.heard -cne 'Created added.txt, Deleted added.txt, Created renamed.txt, Deleted renamed.txt, Created own.txt, Renamed other.txt, Deleted other.txt') { throw "the watcher hears something else: $($said | ConvertTo-Json -Compress)" }; $said
} }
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
# The app's PC has no network for three minutes, as while a router restarts: longer than a lost stream is kept. The card says that it goes on
# by itself, the window connects again (a new session), and the folder is on the desktop again without anybody adding it.
App-Step 'folderReturn' {
  $id = (Server-State).sessions[0].id; [IO.File]::WriteAllText("$pc\before.txt", 'before'); $said = [ordered]@{}; $at = Get-Date
  $null = Invoke-RestMethod -Method Post "$control/away?ms=180000"; $back = (Get-Date).AddMilliseconds(180000)
  $said.card = (Wait-For 'the card of a network that is away' 170 { Find-Words $apps 'reconnects automatically when' }).Current.Name; $said.cardMs = [int]((Get-Date) - $at).TotalMilliseconds; Save-Screen 'network-away'
  Start-Sleep -Milliseconds ([Math]::Max(1, [int]($back - (Get-Date)).TotalMilliseconds)); $said.before = @((Server-State).sessions | ForEach-Object { "$($_.id -eq $id) $($_.attached)" }) -join ', '
  $null = Wait-For 'a new connection by itself' 60 { (Server-State).sessions | Where-Object { $_.attached -and $_.ready -and $_.id -ne $id } }; $said.streamMs = [int]((Get-Date) - $back).TotalMilliseconds
  $null = Wait-For 'the folder again' 30 { $d = Find-Drive; if ($d) { $script:drive = $d.RootDirectory.FullName.TrimEnd('\'); [IO.File]::ReadAllText("$script:drive\before.txt") -eq 'before' } }; $said.folderMs = [int]((Get-Date) - $back).TotalMilliseconds
  [IO.File]::WriteAllText("$script:drive\after-return.txt", 'works'); if ([IO.File]::ReadAllText("$pc\after-return.txt") -ne 'works') { throw 'what was written is not on the PC' }; $said.drive = $script:drive; $said
}
App-Step 'folderClose' { Close-Desktop; $at = Get-Date; $null = Wait-For 'the end of the drive' 20 { -not (Find-Drive) }; [int]((Get-Date) - $at).TotalMilliseconds }
App-Step 'folderAgain' { $opened = Open-Desktop; Start-Sleep 3; if (Find-Drive) { throw 'the folder is shared before anybody chose it' }; $ms = Share-Folder; if ([ProbeFiles]::Hash("$script:drive\big.bin") -ne [ProbeFiles]::Hash("$pc\big.bin")) { throw 'the big file differs' }; [ordered]@{ readyMs = $opened.readyMs; driveMs = $ms } }
# A stick: a small disk of its own that fills up, is pulled while its folder is shared, and is in again; nobody presses anything in the app.
# Then another one has its letter and a folder of the same name: that one is not shared.
function Disk-Part([string[]]$lines) { [IO.File]::WriteAllLines("$made-disk.txt", $lines); $said = & diskpart.exe /s "$made-disk.txt"; if ($LASTEXITCODE -ne 0) { throw "diskpart: $($said -join ' ')" } }
function New-Stick([string]$file) {
  # Without this service Explorer does not ask to format a disk that is about to be formatted, over the app's window.
  Stop-Service ShellHWDetection -Force
  try { Disk-Part @("create vdisk file=`"$file`" maximum=40 type=expandable", "select vdisk file=`"$file`"", 'attach vdisk', 'create partition primary', 'format fs=ntfs label=stick quick', 'assign letter=V') } finally { Start-Service ShellHWDetection }
  $null = New-Item -ItemType Directory 'V:\probe stick'; [IO.File]::WriteAllText('V:\probe stick\which.txt', $file)
}
App-Step 'folderStick' {
  $said = [ordered]@{}; $here = 'V:\probe stick'; $first = $script:drive; $one = "$made-stick.vhd"; $other = "$made-other.vhd"
  function Which { try { [IO.File]::ReadAllText("$there\which.txt") } catch { '' } }
  function Pull([string]$file) { Disk-Part @("select vdisk file=`"$file`"", 'detach vdisk') }
  try {
    New-Stick $one; $said.sharedMs = Share-Folder $here; $there = $script:drive; if ((Which) -ne $one) { throw "the drive holds another file: $(Which)" }
    # The panel is closed, as after any choice: open, it says the same itself, and the app's short notices beside it are not told to other programs.
    [Probe.Keys]::Press(27, 0); $null = Wait-For 'the closed panel' 10 { -not (Find-Words $apps '^Add folder') }
    # More than the disk holds: the program hears that it is full, and the drive shows the file as long as it is on the disk.
    $said.full = try { [IO.File]::WriteAllBytes("$there\big.bin", (New-Object byte[] 60MB)); 'written' } catch { '{0:x8}' -f $_.Exception.GetBaseException().HResult }; if ($said.full -ne '80070070') { throw "60 MB on a disk of 40: $($said.full)" }
    Start-Sleep 2; $said.fullSize = (Get-Item "$there\big.bin").Length; if ($said.fullSize -ne (Get-Item "$here\big.bin").Length) { throw "the drive says $($said.fullSize), the disk $((Get-Item "$here\big.bin").Length)" }; [IO.File]::Delete("$there\big.bin")
    $at = Get-Date; Pull $one; $null = Wait-For 'the end of the folder' 15 { -not (Which) }; $said.goneMs = [int]((Get-Date) - $at).TotalMilliseconds
    $said.goneLine = (Wait-For 'what the app says about it' 10 { Find-Words $apps 'opened right now' }).Current.Name; Save-Screen 'stick-pulled'
    $at = Get-Date; Disk-Part @("select vdisk file=`"$one`"", 'attach vdisk'); $null = Wait-For 'the folder again' 20 { (Which) -eq $one }; $said.backMs = [int]((Get-Date) - $at).TotalMilliseconds
    $said.backLine = (Wait-For 'what the app says about it' 10 { Find-Words $apps 'connected again' }).Current.Name; Save-Screen 'stick-back'
    [IO.File]::WriteAllText("$there\after.txt", 'works'); if ([IO.File]::ReadAllText("$here\after.txt") -ne 'works') { throw 'what was written is not on the disk' }
    Pull $one; $null = Wait-For 'the end of the folder' 15 { -not (Which) }; New-Stick $other; Start-Sleep 12; if (Which) { throw "another disk is shared by itself: $(Which)" }; $said
  } finally { foreach ($file in $one, $other) { if (Test-Path $file) { try { Pull $file } catch { }; Remove-Item $file -ErrorAction SilentlyContinue } }; $script:drive = $first }
}
App-Step 'folderEnd' { Close-Desktop; $rows = @(Host-Rows $began 247); ($rows | ForEach-Object { "$($_.values.stage)/$($_.values.error)" }) -join ' ' }
