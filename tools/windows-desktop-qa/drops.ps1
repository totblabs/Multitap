# Files dragged from the PC onto the desktop (run.ps1 -App ... -Devices drops): a real drag of the mouse from a real
# Explorer window over the app's picture, through the server, to what the real Host finds at that place of the desktop:
# an open folder, a folder's icon, the bare desktop, a program that takes files and one that takes none.
#
# PC and desktop are one machine here, so the window that shows the desktop would lie over the place the files go to. It
# is pushed half a screen to the left: what it shows at x is then half a screen to the right of the pointer, on the free
# half, and a drop that lands where the pointer is instead of where the picture says is found out.
. (Join-Path $here 'files.ps1'); . (Join-Path $here 'explorer.ps1')
$drag = 'C:\probe drag'; $into = 'C:\probe dropped'; $given = 'C:\probe given'; $script:half = 0; $script:list = $null; $script:program = $null; $script:let = Get-Date
$script:room = $null
function Read-Room { $script:room = [Drawing.Rectangle]::new(0, 0, [ProbeDrag]::Width, [ProbeDrag]::Height) }
Read-Room
# For a failure: every window on the screen, what the app wrote down, and where files of the drops are.
function Tell-Drops([string]$name) {
  $lines = @("== $name $((Get-Date).ToString('HH:mm:ss.fff'))"); try {
    $lines += [Windows.Automation.AutomationElement]::RootElement.FindAll([Windows.Automation.TreeScope]::Children, [Windows.Automation.Condition]::TrueCondition) | ForEach-Object { "window $($_.Current.ClassName) '$($_.Current.Name)' $($_.Current.BoundingRectangle) process $($_.Current.ProcessId)" }
    $lines += Get-ChildItem $into, $given, ([Environment]::GetFolderPath('Desktop')) -Recurse -File -ErrorAction SilentlyContinue | Select-Object -First 60 | ForEach-Object { "file $($_.FullName) $($_.Length)" }
    $lines += Host-Rows $script:let 253 | ForEach-Object { "host $($_ | ConvertTo-Json -Compress -Depth 6)" }
    $lines += Invoke-RestMethod "$control/events" | ForEach-Object { $_ } | Where-Object { $_.event -eq 'clipboard' } | Select-Object -Last 20 | ForEach-Object { "app $($_ | ConvertTo-Json -Compress -Depth 6)" }
  } catch { $lines += "$_" }; $lines | Add-Content (Join-Path $Out 'drops.txt') -Encoding UTF8
}
function Drop-Step([string]$name, [scriptblock]$run) { App-Step $name $run; if ($steps[$steps.Count - 1].error) { Tell-Drops $name } }
# What became of the drops since a moment, as both sides wrote it down: the Host (253: 15 taken, 16 refused, 17 failed) and the app (14).
function Drop-Rows([DateTime]$since) { @(Host-Rows $since 253 | Where-Object { $_.values.stage -in 15, 16, 17 }) }
function App-Drops([DateTime]$since) { $from = $since.ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ss.fffZ'); @(Invoke-RestMethod "$control/events" | ForEach-Object { $_ } | Where-Object { $_.event -eq 'clipboard' -and $_.values.action -eq 14 -and [string]::CompareOrdinal($_.time, $from) -ge 0 }) }
# Drags what lies at $from and lets go of it over the picture of $to. The moment before it lets go is kept as a picture:
# the words beside the pointer are on it.
function Drop-On([int[]]$from, [int[]]$to, [string]$picture) {
  if ($to[0] -lt $script:half) { throw "the place $($to -join ',') lies under the app" }
  [ProbeDrag]::Take($from[0], $from[1], $to[0] - $script:half, $to[1]); Save-Screen $picture; $script:let = Get-Date; [ProbeDrag]::Release()
}
function Host-Said([int]$stage, [int]$seconds) {
  $row = Wait-For 'what the Host says about the drop' $seconds { Drop-Rows $script:let | Select-Object -First 1 }; $v = $row.values; $names = @{ 15 = 'taken'; 16 = 'refused'; 17 = 'failed' }
  if ($v.stage -ne $stage) { throw "the drop was $($names[[int]$v.stage]) (error $($v.error), under it $($v.items)), not $($names[$stage])" }
  [ordered]@{ said = $names[[int]$v.stage]; under = @('nothing', 'Explorer', 'a program')[[int]$v.items]; hostMs = $v.kib }
}
# The window that shows the desktop, half a screen to the left.
function Push-Aside {
  $w = Session-Window; if (-not $w) { throw 'no window of the desktop' }; $script:half = [int]($room.Width / 2); [void][ProbeView]::SetWindowPos($w, [IntPtr]::Zero, -$script:half, 0, 0, 0, 0x15); Start-Sleep 1
  $frame = [ProbeView]::Frame($w); if ($frame -notlike "-$($script:half),0 *") { throw "the window went to $frame" }; $frame
}
# Explorer of Windows 11 gives the files the time they had; the one before (Server 2022, Windows 10) the time of the copy.
$script:keepsTimes = [Environment]::OSVersion.Version.Build -ge 22000
function Read-Tree([string]$root, [bool]$times) { $tree = [ProbeFiles]::Tree($root); if (-not $times) { foreach ($key in @($tree.Keys)) { $tree[$key] = $tree[$key] -replace ' \d{4}-\d\d-\d\d \d\d:\d\d:\d\d ', ' ' } }; $tree }
function Times-Kept([string]$wanted, [string]$found) { if ([ProbeFiles]::Differences((Read-Tree $wanted $true), (Read-Tree $found $true))) { 'the time of the copy' } else { 'as they were' } }
function Wait-Same([string]$wanted, [string]$found, [int]$seconds) {
  $end = (Get-Date).AddSeconds($seconds); while ($true) { $said = try { [ProbeFiles]::Differences((Read-Tree $wanted $script:keepsTimes), (Read-Tree $found $script:keepsTimes)) } catch { "$_" }; if (-not $said) { break }; if ((Get-Date) -gt $end) { throw "$wanted in $found after $seconds s: $said" }; Start-Sleep -Milliseconds 300 }
  [int]((Get-Date) - $script:let).TotalMilliseconds
}

App-Step 'dropMake' {
  foreach ($root in $drag, $into, $given) { if (Test-Path $root) { Remove-Item $root -Recurse -Force } }
  [ProbeFiles]::Fill("$drag\one.txt", 2000, 1); [ProbeFiles]::Fill("$drag\$korean.txt", 3000, 2); [ProbeFiles]::Fill("$drag\all\big.bin", 60MB, 3); [ProbeFiles]::Fill("$drag\all\empty.txt", 0, 4); [ProbeFiles]::Fill("$drag\all\$korean $picture.txt", 100, 5)
  foreach ($i in 1..300) { [ProbeFiles]::Fill("$drag\all\many\$([Math]::Floor($i / 50))\file $i.dat", 97 * $i, $i) }; $null = New-Item -ItemType Directory "$drag\all\nothing in it"
  foreach ($root in "$into\open", "$into\icon\into here", $given) { $null = New-Item -ItemType Directory $root }; "$(@(Get-ChildItem $drag -Recurse -File).Count) files"
} -Needed
App-Step 'dropConnect' {
  $opened = Open-Desktop; Start-Sleep 1; Read-Room; $frame = Push-Aside
  # The app's own list and the machine's console go down: a drop on the bare desktop has to meet the desktop.
  foreach ($window in [Windows.Automation.AutomationElement]::RootElement.FindAll([Windows.Automation.TreeScope]::Children, [Windows.Automation.Condition]::TrueCondition)) {
    $list = $window.Current.ClassName -eq 'MULTITAP_CLIENT_WINDOW' -and $window.Current.Name -eq 'Multitap'; if ($window.Current.BoundingRectangle.X -lt -20000 -or -not ($list -or $window.Current.ClassName -in 'ConsoleWindowClass', 'CASCADIA_HOSTING_WINDOW_CLASS')) { continue }
    $handle = [IntPtr]$window.Current.NativeWindowHandle; if ($list) { $script:list = $handle }; [void][ProbeView]::ShowWindow($handle, 7)
  }
  $x = $script:half; $w = $room.Width - $x; $script:source = Open-Folder $drag $x 0 $w ([int]($room.Height * 0.4)); $script:target = Open-Folder "$into\open" $x ([int]($room.Height * 0.41)) $w ([int]($room.Height * 0.4)); Rest-Mouse; Start-Sleep 2
  $explorer = Get-Process explorer | Select-Object -First 1; $worker = @(Get-Process MultitapHost | ForEach-Object { "$($_.SessionId):$([ProbeDrag]::Level($_.Id))" }) -join ' '
  [ordered]@{ readyMs = $opened.readyMs; screen = "$($room.Width)x$($room.Height)"; app = $frame; levels = "Explorer $([ProbeDrag]::Level($explorer.Id)), app $([ProbeDrag]::Level(@(App-Ids)[0])), Host $worker, this $([ProbeDrag]::Level($PID))" }
} -Needed
Drop-Step 'dropFile' {
  [Windows.Forms.Clipboard]::SetText('what was copied before'); Start-Sleep 1; Drop-On (Item-Place $script:source 'one.txt') (Free-Place $script:target) 'drop-file'; $said = Host-Said 15 20
  $null = Wait-For 'the file in the folder' 20 { (Test-Path "$into\open\one.txt") -and [ProbeFiles]::Hash("$into\open\one.txt") -eq [ProbeFiles]::Hash("$drag\one.txt") }; $said.thereMs = [int]((Get-Date) - $script:let).TotalMilliseconds
  if (@(Get-ChildItem "$into\open").Count -ne 1) { throw "in the folder: $((Get-ChildItem "$into\open").Name -join ', ')" }; if (-not (Test-Path "$drag\one.txt")) { throw 'the file is gone from the PC' }
  $held = [Windows.Forms.Clipboard]::GetText(); if ($held -ne 'what was copied before') { throw "the clipboard holds `"$held`"" }; $said
}
# A folder with 300 small files, a big one and an empty folder.
Drop-Step 'dropFolder' {
  Drop-On (Item-Place $script:source 'all') (Free-Place $script:target) 'drop-folder'; $said = Host-Said 15 30; Start-Sleep 2; Save-Screen 'drop-folder-copying'; $said.wholeMs = Wait-Same "$drag\all" "$into\open\all" 180; $said.times = Times-Kept "$drag\all" "$into\open\all"; $said
}
# On the icon of a folder: into that one, not into the one its window shows.
Drop-Step 'dropIcon' {
  [void][ProbeView]::PostMessage($script:target, 0x10, [IntPtr]::Zero, [IntPtr]::Zero); Start-Sleep 1; $script:target = Open-Folder "$into\icon" $script:half ([int]($room.Height * 0.41)) ($room.Width - $script:half) ([int]($room.Height * 0.4)); Start-Sleep 1
  Drop-On (Item-Place $script:source "$korean.txt") (Item-Place $script:target 'into here') 'drop-icon'; $said = Host-Said 15 20
  $null = Wait-For 'the file in the inner folder' 20 { (Test-Path "$into\icon\into here\$korean.txt") -and [ProbeFiles]::Hash("$into\icon\into here\$korean.txt") -eq [ProbeFiles]::Hash("$drag\$korean.txt") }; if (Test-Path "$into\icon\$korean.txt") { throw 'the file went into the outer folder' }; $said
}
# The desktop stays usable while a copy runs (the picture drop-while-second shows it, with the card in the corner): a second drop is
# taken at once, and both arrive whole.
Drop-Step 'dropWhileCopying' {
  Drop-On (Item-Place $script:source 'all') (Free-Place $script:target) 'drop-while-first'; $null = Host-Said 15 30; $letFirst = $script:let
  Drop-On (Item-Place $script:source 'one.txt') (Free-Place $script:target) 'drop-while-second'; $after = [int]($script:let - $letFirst).TotalMilliseconds
  $there = @(Get-ChildItem "$into\icon\all" -Recurse -File -ErrorAction SilentlyContinue).Count; if ($there -ge 303) { throw 'the first copy was over before the second drop' }
  $said = Host-Said 15 30; $null = Wait-For 'the file dropped during the copy' 120 { (Test-Path "$into\icon\one.txt") -and [ProbeFiles]::Hash("$into\icon\one.txt") -eq [ProbeFiles]::Hash("$drag\one.txt") }; $said.thereMs = [int]((Get-Date) - $script:let).TotalMilliseconds
  $script:let = $letFirst; $said.wholeMs = Wait-Same "$drag\all" "$into\icon\all" 180; $said.afterMs = $after; $said.filesThere = $there; $said
}
Drop-Step 'dropDesktop' {
  $bare = @([int]($script:half + ($room.Width - $script:half) * 0.5), [int]($room.Height * 0.88)); $desk = Join-Path ([Environment]::GetFolderPath('Desktop')) 'one.txt'; if (Test-Path $desk) { Remove-Item $desk }
  Drop-On (Item-Place $script:source 'one.txt') $bare 'drop-desktop'; $said = Host-Said 15 20
  $null = Wait-For 'the file on the desktop' 20 { (Test-Path $desk) -and [ProbeFiles]::Hash($desk) -eq [ProbeFiles]::Hash("$drag\one.txt") }; Remove-Item $desk; $said
}
# A program of its own: it copies the files it is given (as real files, the way an upload field takes them) to C:\probe given.
function Open-Program([switch]$Refuses) {
  Close-Program; [void][ProbeView]::ShowWindow($script:target, 7); $script:program = Start-Process powershell.exe -ArgumentList (@('-NoProfile', '-Sta', '-ExecutionPolicy', 'Bypass', '-File', "`"$here\drop-window.ps1`"", '-Out', "`"$given`"", '-X', $script:half, '-Y', [int]($room.Height * 0.41), '-Width', ($room.Width - $script:half), '-Height', [int]($room.Height * 0.4)) + @(if ($Refuses) { '-Refuses' })) -PassThru -WindowStyle Hidden
  $script:window = [IntPtr][long](Wait-For 'the window of the program' 30 { Get-Content "$given\ready" -ErrorAction SilentlyContinue }); Start-Sleep -Milliseconds 500; @([int]($script:half + ($room.Width - $script:half) / 2), [int]($room.Height * 0.65))
}
function Close-Program { if ($script:program -and -not $script:program.HasExited) { Stop-Process -Id $script:program.Id -Force }; $script:program = $null; Remove-Item "$given\*" -Recurse -Force }
Drop-Step 'dropProgram' {
  $at = Open-Program; Need-Top $script:window $at; Drop-On (Item-Place $script:source "$korean.txt") $at 'drop-program'; $said = Host-Said 15 20
  $null = Wait-For 'the file at the program' 20 { Test-Path "$given\done" }; $said.got = [IO.File]::ReadAllText("$given\done"); if ([ProbeFiles]::Hash("$given\$korean.txt") -ne [ProbeFiles]::Hash("$drag\$korean.txt")) { throw 'the program read another file' }; $said
}
Drop-Step 'dropRefused' {
  $at = Open-Program -Refuses; Need-Top $script:window $at; Drop-On (Item-Place $script:source 'one.txt') $at 'drop-refused'; $said = Host-Said 16 20
  $said.app = (Wait-For 'what the app says about it' 5 { Find-Words $apps 'take files' }).Current.Name; Save-Screen 'drop-refused-said'; $said
}
# Over the picture and back, and Escape in the middle: nothing is dropped.
App-Step 'dropNot' {
  Close-Program; $from = Item-Place $script:source 'one.txt'; $over = @([int]($script:half * 0.4), [int]($room.Height * 0.7)); $script:let = Get-Date
  [ProbeDrag]::Take($from[0], $from[1], $over[0], $over[1]); [ProbeDrag]::Carry($over[0], $over[1], $from[0], $from[1]); [ProbeDrag]::Release(); Start-Sleep 1
  [ProbeDrag]::Take($from[0], $from[1], $over[0], $over[1]); [Probe.Keys]::Press(27, 0); Start-Sleep -Milliseconds 300; [ProbeDrag]::Release(); Start-Sleep 3
  $rows = @(Drop-Rows $script:let); if ($rows.Count) { throw "$($rows.Count) drops, the first with stage $($rows[0].values.stage)" }; 'nothing was dropped'
}
# The connection is still a good one: it was cut, and a drop works at the resumed one.
Drop-Step 'dropAfterCut' {
  $id = (Server-State).sessions[0].id; $null = Invoke-RestMethod -Method Post "$control/cut"; $null = Wait-For 'the app again' 15 { (Server-State).sessions | Where-Object { $_.attached -and $_.ready -and $_.id -eq $id } }; Start-Sleep 5
  Remove-Item "$into\icon\*.txt" -ErrorAction SilentlyContinue; $script:target = Open-Folder "$into\icon" $script:half ([int]($room.Height * 0.41)) ($room.Width - $script:half) ([int]($room.Height * 0.4)); Start-Sleep 1; Drop-On (Item-Place $script:source 'one.txt') (Free-Place $script:target) 'drop-after-cut'; $said = Host-Said 15 20; $null = Wait-For 'the file in the folder' 20 { Test-Path "$into\icon\one.txt" }; $said
}
App-Step 'dropEnd' {
  foreach ($w in $script:source, $script:target) { if ($w) { [void][ProbeView]::PostMessage($w, 0x10, [IntPtr]::Zero, [IntPtr]::Zero) } }; $w = Session-Window; [void][ProbeView]::SetWindowPos($w, [IntPtr]::Zero, 0, 0, 0, 0, 0x15); Start-Sleep 1
  # With the mouse: another window may have the keyboard. The app brings its list back when it put it down itself; the one this test put
  # down comes back afterwards (over the question it would take the click).
  [void][ProbeView]::PostMessage($w, 0x10, [IntPtr]::Zero, [IntPtr]::Zero); Start-Sleep 1; $null = Click-Words $apps '^Disconnect$' 10; $null = Wait-For 'the end of the session' 15 { -not (Server-State).sessions }
  if ($script:list) { [void][ProbeView]::ShowWindow($script:list, 4) }; $null = Wait-For 'the desktop list' 15 { Find-Words $apps $card }
  # What the app wrote down: every drop, with its answer (stage 2 taken, 3 refused) and how long the answer took.
  $rows = Wait-For 'the drops in the app''s own record' 90 { $v = App-Drops $began; if ($v.Count -ge 8) { ,$v } }; (@($rows | ForEach-Object { "$($_.values.stage) in $($_.values.elapsedMs) ms" }) -join ', ')
}
