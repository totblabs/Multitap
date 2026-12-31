# Files dragged from the desktop to the PC (run.ps1 -App ... -Devices drags): a real drag of the mouse that begins on a file in
# the app's picture, leaves the window and ends in a folder of the PC, on its bare desktop and in a program that takes files.
#
# The mouse at the PC and the one on the desktop have to be two here: the PC's pointer is over its own folder while the
# desktop's stays where it left the picture. So the app runs in a second session of this machine, signed in over Remote
# Desktop (second-person.ps1), and shows the first one, whose real Host streams it. What lies where on the desktop is asked
# in this session; the mouse is moved in the second one only.
. (Join-Path $here 'files.ps1'); . (Join-Path $here 'explorer.ps1'); . (Join-Path $here 'second-person.ps1')
$desk = 'C:\probe desk'; $other = 'C:\probe other'; $pc = 'C:\probe pc'; $script:let = Get-Date; $script:map = $null; $script:source = $null
# For a failure: both screens' windows, what the Host and the app wrote down, and where files are.
function Tell-Drags([string]$name) {
  $lines = @("== $name $((Get-Date).ToString('HH:mm:ss.fff'))"); $look = { [Windows.Automation.AutomationElement]::RootElement.FindAll([Windows.Automation.TreeScope]::Children, [Windows.Automation.Condition]::TrueCondition) | ForEach-Object { "window $($_.Current.ClassName) '$($_.Current.Name)' $($_.Current.BoundingRectangle) process $($_.Current.ProcessId)" } }
  try {
    $lines += & $look; $lines += 'the second session:'; $lines += In-Second $look
    $lines += Get-ChildItem $desk, $other, $pc -Recurse -File -ErrorAction SilentlyContinue | Where-Object { $_.FullName -notlike '*\many\*' } | Select-Object -First 60 | ForEach-Object { "file $($_.FullName) $($_.Length)" }
    $lines += Host-Rows $script:let 253 | ForEach-Object { "host $($_ | ConvertTo-Json -Compress -Depth 6)" }
    $lines += Invoke-RestMethod "$control/events" | ForEach-Object { $_ } | Where-Object { $_.event -eq 'clipboard' } | Select-Object -Last 20 | ForEach-Object { "app $($_ | ConvertTo-Json -Compress -Depth 6)" }
  } catch { $lines += "$_" }; $lines | Add-Content (Join-Path $Out 'drags.txt') -Encoding UTF8
}
# PROBE_DRAGS names the drags to do; none: all.
function Drag-Step([string]$name, [scriptblock]$run) {
  if ($env:PROBE_DRAGS -and $name -notin $env:PROBE_DRAGS.Split(',')) { return }; App-Step $name $run; if ($steps[$steps.Count - 1].error) { Tell-Drags $name; try { In-Second { [ProbeDrag]::Release() } } catch { } } }
# Where a place of the desktop is in the second session: the pointer is moved to two places there, and the desktop's own followed.
function Read-Map {
  $at = foreach ($place in @(220, 260), @(820, 600)) { $null = In-Second { param($x, $y) [ProbeDrag]::Move($x - 3, $y); Start-Sleep -Milliseconds 100; [ProbeDrag]::Move($x, $y); Start-Sleep -Milliseconds 700 } $place; , [ProbeDrag]::At() }
  $script:map = @{ x = 220 - $at[0][0]; y = 260 - $at[0][1] }; $wide = $at[1][0] - $at[0][0]; $high = $at[1][1] - $at[0][1]
  if ([Math]::Abs($wide - 600) -gt 2 -or [Math]::Abs($high - 340) -gt 2) { throw "600x340 at the PC were ${wide}x$high on the desktop ($($at[0] -join ',') and $($at[1] -join ','))" }; "the picture begins at $($script:map.x),$($script:map.y)"
}
function At-Pc([int[]]$at) { @(($at[0] + $script:map.x), ($at[1] + $script:map.y)) }
# Drags what lies at a place of the desktop to a place of the PC. The moment before it lets go is kept as a picture.
function Drag-To([int[]]$from, [int[]]$to, [string]$picture, [switch]$Hold) {
  $begin = At-Pc $from; $script:let = Get-Date; $null = In-Second { param($x0, $y0, $x1, $y1) [ProbeDrag]::Take($x0, $y0, $x1, $y1); Start-Sleep -Milliseconds 300 } ($begin + $to); Save-Screen "$picture-desktop"
  if (-not $Hold) { In-Second { [ProbeDrag]::Release() } }
}
function Grab-Rows { @(Host-Rows $script:let 253 | Where-Object { $_.values.stage -in 18, 19 }) }
function Host-Found([int]$items) { $row = Wait-For 'what the Host says about the drag' 10 { Grab-Rows | Select-Object -First 1 }; if ($row.values.stage -ne 18 -or $row.values.items -ne $items) { throw "the Host found $($row.values | ConvertTo-Json -Compress)" }; [ordered]@{ items = $row.values.items; hostMs = $row.values.kib } }
# The button is up on the desktop again, and nothing holds its pointer.
function Need-Free { Start-Sleep -Milliseconds 500; $held = [Probe.Held]::GetAsyncKeyState(1); if ($held -band 0x8000) { throw 'the button is still down on the desktop' } }
Add-Type -Namespace Probe -Name Held -MemberDefinition '[DllImport("user32.dll")] public static extern short GetAsyncKeyState(int key);'
function Folder-Free([string]$path) { In-Second { param($path) $w = Open-Folder $path 1010 0 590 430; Start-Sleep 1; Free-Place $w } @($path) }
function Wait-There([string]$wanted, [string]$found, [int]$seconds) {
  $null = Wait-For "$found, the same as $wanted" $seconds { (Test-Path $found) -and [ProbeFiles]::Hash($found) -eq [ProbeFiles]::Hash($wanted) }; [int]((Get-Date) - $script:let).TotalMilliseconds
}
function Whole-Tree([string]$wanted, [string]$found, [int]$seconds) {
  $end = (Get-Date).AddSeconds($seconds); while ($true) { $said = try { [ProbeFiles]::Differences((Read-Tree $wanted $script:keepsTimes), (Read-Tree $found $script:keepsTimes)) } catch { "$_" }; if (-not $said) { break }; if ((Get-Date) -gt $end) { throw "$wanted in $found after $seconds s: $said" }; Start-Sleep -Milliseconds 300 }
  [int]((Get-Date) - $script:let).TotalMilliseconds
}

# Windows' mark of what came from elsewhere, on every file: Explorer sets it from what the app's object (the Host's, on the desktop) says for
# each one. Up to app 1.1.111 and Host 1.1.114 the object said it once for all of them: from Windows 11 24H2 and Server 2025 on, only the first
# file had the mark for certain, and Explorer read behind the end of the object's memory for the others, which ended it now and then.
function Need-Marks([string]$path, [string]$program, [string]$from) {
  $files = @(Get-Item -LiteralPath $path | ForEach-Object { if ($_.PSIsContainer) { Get-ChildItem -LiteralPath $path -Recurse -File } else { $_ } }); $end = (Get-Date).AddSeconds(10)
  while ($true) { $bare = @($files | Where-Object { "$(Get-Content -LiteralPath $_.FullName -Stream 'Zone.Identifier' -ErrorAction SilentlyContinue)" -notmatch 'ZoneId=3' }); if (-not $bare.Count -or (Get-Date) -gt $end) { break }; Start-Sleep -Milliseconds 500 }
  $said = "$($files.Count - $bare.Count) of $($files.Count)"; if ($bare.Count -and [version]("$((Get-Item $program).VersionInfo.ProductVersion)" -replace '[^0-9.].*$') -ge [version]$from) { throw "$said have the mark of a file from elsewhere; without it: $(@($bare | Select-Object -First 5 | ForEach-Object Name) -join ', ')" }; $said
}
function App-Marks([string]$path) { Need-Marks $path $app '1.1.112' }

# An Explorer that ends leaves its memory behind: the event alone does not say what it read.
$dumps = Join-Path $Out 'explorer-dumps'; $null = New-Item -ItemType Directory -Force $dumps; & icacls.exe $dumps /grant '*S-1-5-32-545:(OI)(CI)M' | Out-Null
$key = 'HKLM:\SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps\explorer.exe'; $null = New-Item -Path $key -Force
$null = New-ItemProperty $key DumpFolder -PropertyType ExpandString -Value $dumps -Force; $null = New-ItemProperty $key DumpCount -PropertyType DWord -Value 4 -Force; $null = New-ItemProperty $key DumpType -PropertyType DWord -Value 1 -Force

App-Step 'dragMake' {
  foreach ($root in $desk, $other, $pc) { if (Test-Path $root) { Remove-Item $root -Recurse -Force } }
  [ProbeFiles]::Fill("$desk\one.txt", 2000, 1); [ProbeFiles]::Fill("$desk\two.txt", 700000, 6); [ProbeFiles]::Fill("$desk\$korean.txt", 3000, 2); [ProbeFiles]::Fill("$desk\all\big.bin", 60MB, 3); [ProbeFiles]::Fill("$desk\all\empty.txt", 0, 4); [ProbeFiles]::Fill("$desk\all\$korean $picture.txt", 100, 5)
  foreach ($i in 1..300) { [ProbeFiles]::Fill("$desk\all\many\$([Math]::Floor($i / 50))\file $i.dat", 97 * $i, $i) }; $null = New-Item -ItemType Directory "$desk\all\nothing in it", $other
  # The PC's folders belong to the person there.
  foreach ($name in 'file', 'folder', 'two', 'during', 'given', 'after') { $null = New-Item -ItemType Directory "$pc\$name" }; & icacls.exe $pc /grant '*S-1-5-32-545:(OI)(CI)M' /t | Out-Null; "$(@(Get-ChildItem $desk -Recurse -File).Count) files"
} -Needed
# One sign-in for an account: the app of this session ends, and the one of the second takes its place.
App-Step 'dragSecond' { App-Ids | ForEach-Object { Stop-Process -Id $_ -Force }; $null = Wait-For 'the app to end' 20 { -not (App-Ids) }; Start-Second (Join-Path $Out 'second') } -Needed
App-Step 'dragSignIn' {
  In-Second { param($app) $null = Start-Process $app; $null = Wait-For 'the first screen' 60 { Find-Words $apps 'Server setup needed' }; Give-Address } @($app) 120
  In-Second { Sign-In; $null = Click-Words $apps '^Sign out and sign in$' 15; $null = Wait-For 'the desktop list' 30 { Find-Words $apps 'Probe desktop' }; 'signed in' } @() 90
} -Needed
App-Step 'dragConnect' {
  $script:asked = Get-Date; In-Second { param($card) $null = Click-Words $apps $card 30; $null = Wait-For 'the question' 15 { Find-Words $apps '^Connect to Probe desktop' }; Click-Words $apps '^Connect$' 10 } @($card)
  $null = Wait-For 'the stream' 30 { (Server-State).sessions | Where-Object { $_.attached -and $_.ready } }
  # The window that shows the desktop on the left, the PC's own folders on the right. The desktop takes the window's size.
  $said = In-Second {
    $w = Wait-For 'the window of the desktop' 20 { Session-Window }; Start-Sleep 2; $list = $null
    foreach ($id in App-Ids) { foreach ($v in [ProbeView]::Windows($id)) { if ($v.Value -eq 'Multitap') { [void][ProbeView]::ShowWindow($v.Key, 7) } } }
    [void][ProbeView]::ShowWindow($w, 9); [void][ProbeView]::SetWindowPos($w, [IntPtr]::Zero, 0, 0, 1000, 760, 0x44); [void][ProbeView]::SetForegroundWindow($w); Start-Sleep 3
    $note = [ProbeView]::Amber($w); if ($note) { Click $note[0] $note[1]; Start-Sleep 1 }; [ProbeView]::Frame($w)
  }
  $null = Wait-For 'the desktop in the size of the window' 30 { [ProbeDrag]::Width -lt 1010 }; Start-Sleep 3; Send-Back
  # This machine's own console would lie over what is dragged; the test picture has the corner above on the left.
  Clear-View; $script:source = Open-Folder $desk 250 0 ([ProbeDrag]::Width - 250) ([int]([ProbeDrag]::Height * 0.55)); Start-Sleep 2
  # The app sends the mouse once its picture was clicked (here on the bare desktop).
  In-Second { Click 700 620; Start-Sleep -Milliseconds 600 }; $map = try { Read-Map } catch { Tell-Drags 'dragConnect'; throw }
  [ordered]@{ app = $said; desktop = "$([ProbeDrag]::Width)x$([ProbeDrag]::Height)"; map = $map }
} -Needed
# Only when it is named: connects again and again (PROBE_AGAIN times), with the desktop back at two monitors before each, so that the app has
# to change their number first. Once (12-26) the app stood still between that change and its connection.
if ($env:PROBE_DRAGS -and 'connectAgain' -in $env:PROBE_DRAGS.Split(',')) { App-Step 'connectAgain' {
  $times = [int]$(if ($env:PROBE_AGAIN) { $env:PROBE_AGAIN } else { 10 }); $ms = @()
  foreach ($i in 1..$times) {
    In-Second { [void][ProbeView]::PostMessage((Session-Window), 0x10, [IntPtr]::Zero, [IntPtr]::Zero); Start-Sleep 1; $null = Click-Words $apps '^Disconnect$' 10 }
    $null = Wait-For "the end of the session ($i)" 15 { -not (Server-State).sessions }; $asked = Get-Date
    $null = Wait-For "two monitors again ($i)" 60 { $a = Invoke-RestMethod -Method Post "$control/monitors?n=2"; if ($a.ok) { $a } else { Write-Host "       two monitors ($i): $($a | ConvertTo-Json -Compress -Depth 5)"; Start-Sleep 3 } }
    # (The server takes ten changes a minute from one person.)
    Start-Sleep -Milliseconds ([Math]::Max(1000, 6500 - ((Get-Date) - $asked).TotalMilliseconds)); $let = Get-Date
    $null = In-Second { param($card, $file) foreach ($id in App-Ids) { foreach ($v in [ProbeView]::Windows($id)) { if ($v.Value -eq 'Multitap') { [void][ProbeView]::ShowWindow($v.Key, 9); [void][ProbeView]::SetForegroundWindow($v.Key) } } }; $null = Click-Words $apps $card 30
      # No question: what stands there right then, and what the button was at that moment.
      $asked = try { Wait-For 'the question' 2 { Find-Words $apps '^Connect to Probe desktop' } } catch { $null }
      if (-not $asked) { $at = [Windows.Forms.Cursor]::Position; $b = New-Object Drawing.Bitmap 1600, 900; $g = [Drawing.Graphics]::FromImage($b); $g.CopyFromScreen(0, 0, 0, 0, $b.Size); $b.Save($file); $g.Dispose(); $b.Dispose(); $said = (Words | Select-Object -Skip 18) -join ' | '; $null = Click-Words $apps $card 5; $second = try { Wait-For 'the question' 3 { Find-Words $apps '^Connect to Probe desktop' } } catch { $null }; throw "no question 2 s after the press at $($at.X),$($at.Y) (a second press brought it: $([bool]$second)): $said" }
      Click-Words $apps '^Connect$' 10 } @($card, (Join-Path $second.box "no-question-$i.png"))
    $null = Wait-For "the stream ($i)" 30 { (Server-State).sessions | Where-Object { $_.attached -and $_.ready } }; $ms += [int]((Get-Date) - $let).TotalMilliseconds; Start-Sleep 2
  }
  [ordered]@{ times = $times; ms = $ms -join ' ' }
} }
# direct-present-v1: while nothing lies over the picture the app hands it straight to Windows (from 1.1.101). What is on the screen must be
# the same as when Flutter draws it, the toolbar's folded handle included, without a moment of anything else when it changes over; and
# what it saves: the processor time of the app and of its session's desktop, folded, with the bar open (from 1.1.104 it goes along;
# before, Flutter drew again) and with a menu of the bar open (Flutter draws).
$appVersion = [version]((Get-Item $app).VersionInfo.ProductVersion -replace '\+.*'); $direct = $appVersion -ge [version]'1.1.101'; $barToo = $appVersion -ge [version]'1.1.104'
# The test picture's four quarters, and how dark the handle's place in the middle above is, as the second session's screen shows them.
function See-Picture([string]$name) {
  $seen = In-Second { param($x, $y, $middle)
    $b = New-Object Drawing.Bitmap 1100, 260; $g = [Drawing.Graphics]::FromImage($b); $g.CopyFromScreen(0, 0, 0, 0, $b.Size); $g.Dispose()
    $said = foreach ($at in @(30, 30), @(170, 30), @(30, 130), @(170, 130)) { $p = $b.GetPixel($x + $at[0], $y + $at[1]); ($p.R -shr 7), ($p.G -shr 7), ($p.B -shr 7) -join '' }
    $p = $b.GetPixel($x + $middle, $y + 6); $q = $b.GetPixel($x + $middle - 120, $y + 6); $b.Dispose(); [ordered]@{ quarters = $said -join ' '; handle = [int](($p.R + $p.G + $p.B) / 3); beside = [int](($q.R + $q.G + $q.B) / 3) }
  } @($script:map.x, $script:map.y, [int]([ProbeDrag]::Width / 2))
  if ($seen.quarters -ne '100 010 001 110') { throw "${name}: the quarters are $($seen.quarters)" }; $seen
}
# Processor time a second (ms) of the app and of the desktop of its session over some seconds.
function Read-Cost([int]$seconds) {
  $ids = @(App-Ids); $session = (Get-Process -Id $ids[0]).SessionId; $dwm = @(Get-Process dwm | Where-Object { $_.SessionId -eq $session })[0].Id
  $sum = { param($of) (@($of | ForEach-Object { (Get-Process -Id $_).TotalProcessorTime.TotalMilliseconds }) | Measure-Object -Sum).Sum }
  $a = & $sum $ids; $d = & $sum @($dwm); $at = Get-Date; Start-Sleep $seconds; $wall = ((Get-Date) - $at).TotalSeconds; [ordered]@{ app = [int](((& $sum $ids) - $a) / $wall); desktop = [int](((& $sum @($dwm)) - $d) / $wall) }
}
# Presses at a place (or a key) and looks at the red quarter all the while: how often it was read, and how often it was not red.
function Change-Over([int[]]$press, [int]$key) {
  In-Second { param($x, $y, $px, $py, $key)
    $b = New-Object Drawing.Bitmap 1, 1; $g = [Drawing.Graphics]::FromImage($b); $clock = [Diagnostics.Stopwatch]::StartNew(); $read = 0; $wrong = @(); $done = $false
    while ($clock.ElapsedMilliseconds -lt 2500) {
      if (-not $done -and $clock.ElapsedMilliseconds -gt 300) { $done = $true; if ($key) { [Probe.Keys]::Press($key, 0) } else { Click $px $py } }
      $g.CopyFromScreen($x + 30, $y + 30, 0, 0, $b.Size); $p = $b.GetPixel(0, 0); $read++; if ($p.R -lt 150 -or $p.G -gt 100 -or $p.B -gt 100) { $wrong += "$($clock.ElapsedMilliseconds) ms $($p.R),$($p.G),$($p.B)" }
    }
    $g.Dispose(); $b.Dispose(); [ordered]@{ read = $read; wrong = $wrong.Count; first = @($wrong | Select-Object -First 3) -join '; ' }
  } @($script:map.x, $script:map.y, $press[0], $press[1], $key)
}
if ($direct) { Drag-Step 'directPicture' {
  $since = Get-Date; $middle = @(($script:map.x + 492), ($script:map.y + 6)); In-Second { [ProbeDrag]::Move(700, 640) }; Start-Sleep 3; $folded = See-Picture 'direct-folded'; $straight = Read-Cost 8
  $row = Wait-For 'pictures that went straight' 40 { App-Rows $since | Where-Object { $_.values.directFrames -gt 0 } | Select-Object -Last 1 }
  $open = Change-Over $middle 0; $opened = Get-Date; In-Second { [ProbeDrag]::Move(700, 640) }; Start-Sleep 1; $bar = See-Picture 'direct-bar'; $withBar = Read-Cost 8; $counted = $null
  if ($barToo) {
    # The app's own counts of a time that began with the bar open.
    $row2 = Wait-For 'counts of the app with the bar open' 75 { App-Rows $opened | Where-Object { [string]::CompareOrdinal($_.time, $opened.ToUniversalTime().AddMilliseconds($_.values.windowMs).ToString('yyyy-MM-ddTHH:mm:ss.fffZ')) -gt 0 } | Select-Object -First 1 }
    $counted = [ordered]@{ windowMs = $row2.values.windowMs; directFrames = $row2.values.directFrames; entered = $row2.values.directEntered; decodeFps10 = $row2.values.decodeFps10 }
    if ($counted.entered -or $counted.directFrames -lt $counted.windowMs / 1000 * $counted.decodeFps10 / 10 * 0.7) { throw "with the bar open the pictures did not go straight: $($counted | ConvertTo-Json -Compress)" }
  }
  $menu = In-Second { Click-Words $apps '^Screen$' 10 }; Start-Sleep 2; $flutter = Read-Cost 8; In-Second { [Probe.Keys]::Press(27, 0); Start-Sleep -Milliseconds 700 }
  $shut = Change-Over $middle 27; In-Second { [ProbeDrag]::Move(700, 640) }; Start-Sleep 2; $again = See-Picture 'direct-again'; $straight2 = Read-Cost 8
  # The bar took the input from the desktop; a click into the picture (its bare part) gives it back.
  In-Second { Click 700 620; Start-Sleep -Milliseconds 600 }
  $said = [ordered]@{ directFrames = $row.values.directFrames; decodeFps10 = $row.values.decodeFps10; path = $row.values.texturePath; entered = $row.values.directEntered; late = $row.values.directLate; failure = $row.values.directFailure; handle = "$($folded.handle)/$($folded.beside)"; bar = "$($bar.handle)/$($bar.beside)"; again = "$($again.handle)/$($again.beside)"; straight = $straight; withBar = $withBar; counted = $counted; menu = $menu; flutter = $flutter; straight2 = $straight2; open = $open; shut = $shut }
  if ($bar.handle -gt 90 -or $bar.beside -gt 90) { throw "the bar is not over the picture: $($said | ConvertTo-Json -Compress -Depth 5)" }
  if ($folded.handle -gt $folded.beside - 40 -or $again.handle -gt $again.beside - 40) { throw "the handle is not over the picture: $($said | ConvertTo-Json -Compress -Depth 5)" }
  if ($open.wrong -or $shut.wrong) { throw "the picture blinked: $($said | ConvertTo-Json -Compress -Depth 5)" }; $said
} }
# The same over what a person does with the window: moved, larger, over the whole screen, away and back, and as it was.
if ($direct) { Drag-Step 'directWindow' {
  $since = Get-Date; $said = [ordered]@{}
  $place = { param($x, $y, $w, $h) $v = Session-Window; [void][ProbeView]::ShowWindow($v, 9); [void][ProbeView]::SetWindowPos($v, [IntPtr]::Zero, $x, $y, $w, $h, 0x44) }
  # (Over the whole screen the app sends the mouse again after a click, as it does after connecting.)
  $look = { param($name) Start-Sleep 3; In-Second { Click 700 620; Start-Sleep -Milliseconds 600 }; $null = Read-Map; Start-Sleep 1; $seen = See-Picture $name; $said[$name] = "$([ProbeDrag]::Width)x$([ProbeDrag]::Height) at $($script:map.x),$($script:map.y) $($seen.handle)/$($seen.beside)"; if ($seen.handle -gt $seen.beside - 40) { throw "${name}: the handle is not over the picture: $($said | ConvertTo-Json -Compress)" } }
  In-Second $place @(60, 40, 1000, 760); & $look 'moved'
  In-Second $place @(0, 0, 1300, 840); $null = Wait-For 'the desktop in the larger size' 30 { [ProbeDrag]::Width -gt 1200 }; & $look 'larger'
  In-Second { [void][ProbeView]::ShowWindow((Session-Window), 3) }; $null = Wait-For 'the desktop over the whole screen' 30 { [ProbeDrag]::Width -gt 1500 }; & $look 'whole'
  In-Second { $v = Session-Window; [void][ProbeView]::ShowWindow($v, 6); Start-Sleep 3; [void][ProbeView]::ShowWindow($v, 9); [void][ProbeView]::SetForegroundWindow($v) }; & $look 'back'
  In-Second $place @(0, 0, 1000, 760); In-Second $place @(0, 0, 1000, 760); $null = Wait-For 'the desktop in the first size' 30 { [ProbeDrag]::Width -lt 1010 }; & $look 'first'
  $script:source = Open-Folder $desk 250 0 ([ProbeDrag]::Width - 250) ([int]([ProbeDrag]::Height * 0.55)); Start-Sleep 1
  # Each change of the size gives the picture to Flutter and takes it again.
  $sum = { param($name) (@(App-Rows $since) | ForEach-Object { $_.values.$name } | Measure-Object -Sum).Sum }
  $null = Wait-For 'the pictures that went straight again' 60 { (& $sum 'directEntered') -ge 3 -and (App-Rows $since | Select-Object -Last 1).values.directFrames -gt 0 }; $said.entered = & $sum 'directEntered'; $said.late = & $sum 'directLate'
  $failed = @(App-Rows $since | Where-Object { $_.values.directFailure }); if ($failed.Count) { throw "it was given up: $($failed[0].values.directFailure) at $($failed[0].values.directStep): $($said | ConvertTo-Json -Compress)" }; $said
} }
Drag-Step 'dragFile' {
  [Windows.Forms.Clipboard]::SetText('what was copied before'); Start-Sleep 2; $to = Folder-Free "$pc\file"; Drag-To (Item-Place $script:source 'one.txt') $to 'drag-file'; $said = Host-Found 1
  $said.thereMs = Wait-There "$desk\one.txt" "$pc\file\one.txt" 20; $said.marked = App-Marks "$pc\file"; Need-Free; if (@(Get-ChildItem "$pc\file").Count -ne 1) { throw "in the folder: $((Get-ChildItem "$pc\file").Name -join ', ')" }; if (-not (Test-Path "$desk\one.txt")) { throw 'the file is gone from the desktop' }
  $said.time = ((Get-Item "$pc\file\one.txt").LastWriteTimeUtc - (Get-Item "$desk\one.txt").LastWriteTimeUtc).TotalSeconds
  $held = [Windows.Forms.Clipboard]::GetText(); $there = In-Second { [Windows.Forms.Clipboard]::GetText() }; if ($held -ne 'what was copied before' -or $there -ne $held) { throw "the clipboards hold `"$held`" and `"$there`"" }; $said
}
# A folder with 300 small files, a big one and an empty folder.
Drag-Step 'dragFolder' { $to = Folder-Free "$pc\folder"; Drag-To (Item-Place $script:source 'all') $to 'drag-folder'; $said = Host-Found 1; $said.wholeMs = Whole-Tree "$desk\all" "$pc\folder\all" 180; $said.times = Times-Kept "$desk\all" "$pc\folder\all"; $said.marked = App-Marks "$pc\folder"; Need-Free; $said }
# Two files picked with Ctrl.
Drag-Step 'dragTwo' {
  $a = At-Pc (Item-Place $script:source 'one.txt'); $b = At-Pc (Item-Place $script:source 'two.txt'); $to = Folder-Free "$pc\two"
  In-Second { param($x0, $y0, $x1, $y1) Click $x0 $y0; Start-Sleep -Milliseconds 400; [Probe.Keys]::Hold(17, $true); Start-Sleep -Milliseconds 100; Click $x1 $y1; Start-Sleep -Milliseconds 200; [Probe.Keys]::Hold(17, $false); Start-Sleep -Milliseconds 400 } ($a + $b)
  Drag-To (Item-Place $script:source 'two.txt') $to 'drag-two'; $said = Host-Found 2; $null = Wait-There "$desk\one.txt" "$pc\two\one.txt" 20; $said.thereMs = Wait-There "$desk\two.txt" "$pc\two\two.txt" 20; $said.marked = App-Marks "$pc\two"; $said
}
Drag-Step 'dragDesktop' {
  $at = In-Second { foreach ($w in @($shell.Windows())) { $w.Quit() }; Start-Sleep 1; $file = Join-Path ([Environment]::GetFolderPath('Desktop')) 'one.txt'; if (Test-Path $file) { Remove-Item $file }; 'ready' }
  # What is picked from before (two files) would go along.
  $null = In-Second { param($x, $y) Click $x $y; Start-Sleep -Milliseconds 400 } (At-Pc (Free-Place $script:source))
  Drag-To (Item-Place $script:source 'one.txt') @(1300, 650) 'drag-desktop'; $said = Host-Found 1; $said.there = In-Second { $file = Join-Path ([Environment]::GetFolderPath('Desktop')) 'one.txt'; $null = Wait-For 'the file on the bare desktop' 20 { (Test-Path $file) -and (Get-Item $file).Length -eq 2000 }; [ProbeFiles]::Hash($file) }
  if ($said.there -ne [ProbeFiles]::Hash("$desk\one.txt")) { throw 'another file' }; $said
}
# A program that takes files by their names, as an upload field does.
Drag-Step 'dragProgram' {
  In-Second { param($given) $script:program = Start-Process powershell.exe -ArgumentList '-NoProfile', '-Sta', '-ExecutionPolicy', 'Bypass', '-File', "`"$here\drop-window.ps1`"", '-Out', "`"$given`"", '-X', 1020, '-Y', 100, '-Width', 500, '-Height', 400 -PassThru -WindowStyle Hidden; Wait-For 'the window of the program' 30 { Test-Path "$given\ready" } } @("$pc\given")
  Start-Sleep 1; Drag-To (Item-Place $script:source "$korean.txt") @(1270, 320) 'drag-program'; $said = Host-Found 1; $null = Wait-For 'the file at the program' 20 { Test-Path "$pc\given\done" }; if ([ProbeFiles]::Hash("$pc\given\$korean.txt") -ne [ProbeFiles]::Hash("$desk\$korean.txt")) { throw 'the program read another file' }
  $said.got = [IO.File]::ReadAllText("$pc\given\done"); In-Second { Stop-Process -Id $script:program.Id -Force }; Need-Free; $said
}
# A second file while the first copy still runs; the desktop stays usable.
Drag-Step 'dragWhileCopying' {
  $to = Folder-Free "$pc\during"; Drag-To (Item-Place $script:source 'all') $to 'drag-while-first'; $null = Host-Found 1; $first = $script:let; $to = Folder-Free "$pc\during"
  Drag-To (Item-Place $script:source 'one.txt') $to 'drag-while-second'; $there = @(Get-ChildItem "$pc\during\all" -Recurse -File -ErrorAction SilentlyContinue).Count; $said = Host-Found 1; $said.thereMs = Wait-There "$desk\one.txt" "$pc\during\one.txt" 120; $said.filesThere = $there; $script:let = $first; $said.wholeMs = Whole-Tree "$desk\all" "$pc\during\all" 180; $said.marked = App-Marks "$pc\during"; $said
}
# Out of the picture and back in: the desktop's own drag goes on, into another folder of the desktop, and the PC gets nothing.
Drag-Step 'dragBack' {
  $null = Folder-Free "$pc\after"; $window = Open-Folder $other 250 ([int]([ProbeDrag]::Height * 0.56)) ([ProbeDrag]::Width - 250) ([int]([ProbeDrag]::Height * 0.38)); Start-Sleep 2; $into = At-Pc (Free-Place $window 0.25); [ProbeMouse]::Watch(); $null = [ProbeMouse]::Lines(); $null = In-Second { [ProbeMouse]::Watch(); $null = [ProbeMouse]::Lines() }
  Drag-To (Item-Place $script:source 'two.txt') @(1300, 300) 'drag-back' -Hold; $said = Host-Found 1; In-Second { param($x, $y) [ProbeDrag]::Carry(1300, 300, $x, $y); Start-Sleep -Milliseconds 300 } $into; Save-Screen 'drag-back-over'; In-Second { [ProbeDrag]::Release() }
  try { $null = Wait-For 'the file in the other folder of the desktop' 20 { Test-Path "$other\two.txt" } } catch { @('== the mouse on the desktop') + [ProbeMouse]::Lines() + '== the mouse at the PC' + (In-Second { [ProbeMouse]::Lines() }) | Add-Content (Join-Path $Out 'drags.txt') -Encoding UTF8; throw }
  # One press and one release at the PC are one of each on the desktop, however the pointer went.
  $seen = [ProbeMouse]::Lines(); $said.presses = @($seen | Where-Object { $_ -like '* DOWN *' }).Count; $said.releases = @($seen | Where-Object { $_ -like '* UP *' }).Count
  if ($said.presses -ne 1 -or $said.releases -ne 1) { $seen | Add-Content (Join-Path $Out 'drags.txt') -Encoding UTF8; throw "the desktop saw $($said.presses) presses and $($said.releases) releases" }; Need-Free; if (Test-Path "$pc\after\two.txt") { throw 'the PC got it too' }; 
  # Within one drive Explorer moves it, and the file may be seen at both places for a moment: put back once that is over.
  Start-Sleep 2; if (-not (Test-Path "$desk\two.txt")) { Copy-Item "$other\two.txt" "$desk\two.txt" }; $said
}
# Escape outside the picture, and a selection drawn with the mouse that leaves it: nothing goes to the PC, and the desktop can be used at once.
Drag-Step 'dragNot' {
  $place = Folder-Free "$pc\after"; Drag-To (Item-Place $script:source 'one.txt') $place 'drag-escape' -Hold; $null = Host-Found 1; In-Second { [Probe.Keys]::Press(27, 0); Start-Sleep -Milliseconds 400; [ProbeDrag]::Release() }; Need-Free
  Drag-To (Free-Place $script:source) $place 'drag-selection'; Need-Free; Start-Sleep 2; $rows = @(Grab-Rows); if ($rows.Count) { throw "a selection was taken for files: $($rows[0].values | ConvertTo-Json -Compress)" }
  $got = @(Get-ChildItem "$pc\after"); if ($got.Count) { throw "the PC got $($got.Name -join ', ')" }; if (-not (Test-Path "$desk\one.txt")) { throw 'the file is gone from the desktop' }; 'nothing was dropped'
}
# The connection was cut and resumed: a drag works at the resumed one.
Drag-Step 'dragAfterCut' {
  $id = (Server-State).sessions[0].id; $null = Invoke-RestMethod -Method Post "$control/cut"; $null = Wait-For 'the app again' 15 { (Server-State).sessions | Where-Object { $_.attached -and $_.ready -and $_.id -eq $id } }; Start-Sleep 5
  $to = Folder-Free "$pc\after"; Drag-To (Item-Place $script:source 'one.txt') $to 'drag-after-cut'; $said = Host-Found 1; $said.thereMs = Wait-There "$desk\one.txt" "$pc\after\one.txt" 20; $said
}
# The next two steps copy files. The app gives a copy to the other side only while the desktop has the keyboard, so each copy comes after a
# click into its picture. Afterwards both sides hold the text of the first drag again: the second desktop of the later steps is a stand-in
# that takes no copied files.
function Give-Keyboard { $null = In-Second { Click 700 620; Start-Sleep -Milliseconds 600 }; Start-Sleep 2 }
function Text-Again {
  try { Give-Keyboard; [Windows.Forms.Clipboard]::SetText('what was copied before'); $null = Wait-For 'the text at the PC' 20 { (In-Second { [Windows.Forms.Clipboard]::GetText() }) -eq 'what was copied before' } }
  catch { Write-Host "       the text did not come back: $_"; $null = In-Second { [Windows.Forms.Clipboard]::SetText('what was copied before') } }
}
# Copied on the desktop, not dragged: what cannot be read (here a file that is not there) is the newest copy at the PC too, and a paste there says why.
# Up to Host 1.1.109 the PC's clipboard kept what it had, here a file of the PC's own, and the paste gave that one without a word.
if ([version]("$((Get-Item (Join-Path $bin 'MultitapHost.exe')).VersionInfo.ProductVersion)" -replace '[^0-9.].*$') -ge [version]'1.1.110') { Drag-Step 'copyUnreadable' { try {
  $copy = { param($path) $list = New-Object Collections.Specialized.StringCollection; $null = $list.Add($path); [Windows.Forms.Clipboard]::SetFileDropList($list) }
  # The number Windows gives to what a clipboard holds says when the other side has the next copy.
  $number = { if (-not ('Probe.Board' -as [type])) { Add-Type -Namespace Probe -Name Board -MemberDefinition '[DllImport("user32.dll")] public static extern uint GetClipboardSequenceNumber();' }; [Probe.Board]::GetClipboardSequenceNumber() }
  $null = New-Item -ItemType Directory -Force "$pc\paste"; [ProbeFiles]::Fill("$pc\mine.txt", 500, 9); $to = Folder-Free "$pc\paste"; $script:let = Get-Date
  $had = & $number; $null = In-Second $copy @("$pc\mine.txt"); Give-Keyboard; $null = Wait-For 'the PC''s own copy at the desktop' 20 { (& $number) -ne $had }; Start-Sleep 2; $had = In-Second $number
  & $copy "$desk\not there.txt"; $said = In-Second { param($had, $x, $y)
    $clock = [Diagnostics.Stopwatch]::StartNew(); while ([Probe.Board]::GetClipboardSequenceNumber() -eq $had -and $clock.ElapsedMilliseconds -lt 10000) { Start-Sleep -Milliseconds 50 }; $came = [int]$clock.ElapsedMilliseconds; Start-Sleep 2
    Click $x $y; Start-Sleep -Milliseconds 400; [ProbeNotice]::Begin(); [Probe.Keys]::Chord(86, @(17)); $why = try { Wait-For 'the reason' 20 { (Find-Words $apps 'read the copied file').Current.Name } } catch { '' }
    [ordered]@{ newerMs = $came; picture = "$why" -replace '\s+', ' '; notice = @([ProbeNotice]::End()) }
  } (@($had) + $to) 90
  $got = @(Get-ChildItem "$pc\paste"); if ($got.Count) { throw "the paste gave the copy before it ($($got.Name -join ', ')): $($said | ConvertTo-Json -Compress)" }
  if ("$($said.picture) $($said.notice)" -notmatch 'read the copied file') { throw "nothing said why: $($said | ConvertTo-Json -Compress)" }; $said
} finally { Text-Again } } }
# A file of a folder that the PC shares, copied on the desktop and pasted at that PC: the app gives the file to the desktop's drive and waits
# for it from the desktop's clipboard at the same time. (Up to Host 1.1.109 the desktop of an administrator with a split token never got this far.)
Drag-Step 'copyShared' { try {
  $share = "$pc\shared by the PC"; [ProbeFiles]::Fill("$share\one.txt", 3000, 21); [ProbeFiles]::Fill("$share\all\big.bin", 60MB, 22); foreach ($i in 1..40) { [ProbeFiles]::Fill("$share\all\many\file $i.dat", 997 * $i, 30 + $i) }
  $null = In-Second { param($folder)
    if (-not (Find-Words $apps '^Add folder')) {
      $null = Wait-For 'the toolbar' 20 { if (Find-Words $apps '^Shared folder$') { return 'open' }; if (Find-Words $apps 'click to open toolbar') { $null = Click-Words $apps 'click to open toolbar' 5; Start-Sleep 1 } }; $null = Click-Words $apps '^Shared folder$' 10
    }
    $null = Click-Words $apps '^Add folder' 10; $null = Wait-For 'the window to choose a folder' 15 { Find-Words $apps '^Select Folder$' }; Start-Sleep 1; [Probe.Keys]::Type($folder); Start-Sleep -Milliseconds 500; [Probe.Keys]::Press(13, 0); Start-Sleep 1
    if (Find-Words $apps '^Select Folder$') { $null = Click-Words $apps '^Select Folder$' 5 }; Start-Sleep 1; [Probe.Keys]::Press(27, 0); Start-Sleep 1; Click 700 620
  } @($share) 120
  $drive = (Wait-For 'the shared folder as a drive' 30 { [IO.DriveInfo]::GetDrives() | Where-Object { $_.IsReady -and $_.VolumeLabel -like 'shared by the PC*' } | Select-Object -First 1 }).RootDirectory.FullName.TrimEnd('\'); $said = [ordered]@{ drive = $drive }
  $number = { if (-not ('Probe.Board' -as [type])) { Add-Type -Namespace Probe -Name Board -MemberDefinition '[DllImport("user32.dll")] public static extern uint GetClipboardSequenceNumber();' }; [Probe.Board]::GetClipboardSequenceNumber() }
  foreach ($name in 'one.txt', 'all') {
    $into = "$pc\from the drive, $name"; $null = New-Item -ItemType Directory $into; $to = Folder-Free $into; Give-Keyboard; $had = In-Second $number
    $list = New-Object Collections.Specialized.StringCollection; $null = $list.Add("$drive\$name"); [Windows.Forms.Clipboard]::SetFileDropList($list)
    $null = In-Second { param($had, $x, $y) $null = Wait-For 'the copy at the PC' 20 { [Probe.Board]::GetClipboardSequenceNumber() -ne $had }; Start-Sleep -Milliseconds 500; Click $x $y; Start-Sleep -Milliseconds 400; [Probe.Keys]::Chord(86, @(17)) } (@($had) + $to) 60
    $script:let = Get-Date; $said["$name, ms"] = if ($name -eq 'all') { Whole-Tree "$share\all" "$into\all" 180 } else { Wait-There "$share\$name" "$into\$name" 30 }; $said["$name, marked"] = App-Marks $into
  }
  # The desktop has its drive still, and the stream its pictures.
  if ((Get-Item "$drive\one.txt").Length -ne 3000 -or -not ((Server-State).sessions | Where-Object { $_.attached -and $_.ready })) { throw 'the drive or the stream is gone' }; $said
} finally { Text-Again } }
# desktop-drag-v1: into another desktop's window, and out of it into this one. The other desktop is a stand-in Host on the same server
# (second-desktop.mjs): what reaches it is known by length and SHA-256, and what it gives is dropped by the real Host into a real folder.
$script:both = $false; $drags = [version]((Get-Item $app).VersionInfo.ProductVersion -replace '\+.*') -ge [version]'1.1.100'
function Second-Says { Invoke-RestMethod "$control/second" }
function Short-Hash([string]$whole) { $whole.Substring(0, 16).ToUpper() }
# What lies in the second desktop's folder of the list, with what it should be there.
function Need-Same($drop, [string]$root, [string[]]$tops) {
  if ($drop.error -or $drop.result -ne 'taken') { throw "the other desktop says $($drop | Select-Object result, error | ConvertTo-Json -Compress)" }
  $wanted = @{}; foreach ($top in $tops) { foreach ($file in Get-ChildItem "$root\$top" -Recurse -File) { $wanted[$file.FullName.Substring($root.Length + 1).Replace('\', '/')] = $file } }
  $files = @($drop.items | Where-Object { $_.kind -ne 'dir' }); if ($files.Count -ne $wanted.Count) { throw "$($files.Count) files arrived, $($wanted.Count) were dragged" }
  foreach ($file in $files) { $its = $wanted[$file.path]; if (-not $its -or $file.size -ne $its.Length -or (Short-Hash $file.sha256) -ne [ProbeFiles]::Hash($its.FullName)) { throw "$($file.path) is another file there ($($file.size) bytes)" } }
  [ordered]@{ files = $files.Count; bytes = ($files | Measure-Object size -Sum).Sum; ms = $drop.ms; at = "$($drop.x),$($drop.y)" }
}
function Next-Drop([int]$had, [int]$seconds) { Wait-For 'the files at the other desktop' $seconds { $d = @((Second-Says).drops); if ($d.Count -gt $had -and ($d[-1].error -or $null -ne $d[-1].ms)) { $d[-1] } } }
# desktop-switch-v1: Ctrl+Alt+Shift+Tab goes to the other desktop's window and the keyboard goes along; the keys held through it
# are up everywhere afterwards. F24 shows where a key goes: nothing on either desktop does anything with it.
$next = [version]((Get-Item $app).VersionInfo.ProductVersion -replace '\+.*') -ge [version]'1.1.102'; $back = [version]((Get-Item $app).VersionInfo.ProductVersion -replace '\+.*') -ge [version]'1.1.103'
function Front-Desktop([string]$title, [string]$when) {
  In-Second { param($title, $when) $at = Get-Date; $null = Wait-For "$title in front ($when)" 5 { $w = [ProbeView]::GetForegroundWindow(); foreach ($id in App-Ids) { foreach ($v in [ProbeView]::Windows($id)) { if ($v.Key -eq $w -and $v.Value -like "$title*") { $true } } } }; [int]((Get-Date) - $at).TotalMilliseconds } @($title, $when)
}
function Chord-There { In-Second { [Probe.Keys]::Chord(9, @(17, 18, 16)) } }
function Second-Keys { [int](Second-Says).inputs.key }
# F24 held at the PC is down on the real desktop (and the other one hears nothing), or the other one hears it (and here it stays up).
# (Not named Second: In-Second counts its steps in $second.)
function Need-Keyboard([switch]$OnTwo, [string]$when) {
  $had = Second-Keys; $null = In-Second { [Probe.Keys]::Hold(135, $true) }; Start-Sleep -Milliseconds 400; $onOne = [bool]([Probe.Held]::GetAsyncKeyState(135) -band 0x8000); $null = In-Second { [Probe.Keys]::Hold(135, $false) }; Start-Sleep -Milliseconds 300
  $more = (Second-Keys) - $had; if ($onOne -eq [bool]$OnTwo -or ($more -gt 0) -ne [bool]$OnTwo) { throw "$when`: the key was $(if (-not $onOne) { 'not ' })down on the first desktop and the second one heard $more" }
}
function Need-KeysUp([string]$when) {
  $down = @(17, 18, 16, 9, 135 | Where-Object { [Probe.Held]::GetAsyncKeyState($_) -band 0x8000 }); if ($down.Count) { throw "$when`: down on the first desktop: $($down -join ', ')" }
  $down = @(In-Second { Add-Type -Namespace Probe -Name HeldHere -MemberDefinition '[DllImport("user32.dll")] public static extern short GetAsyncKeyState(int key);' -ErrorAction SilentlyContinue; 17, 18, 16, 9, 135 | Where-Object { [Probe.HeldHere]::GetAsyncKeyState($_) -band 0x8000 } } | Where-Object { $_ }); if ($down.Count) { throw "$when`: down at the PC: $($down -join ', ')" }
}
# One desktop open: from the list the keys go to it, from it to the list, and back once more.
if ($next) { Drag-Step 'nextList' {
  $null = In-Second { foreach ($id in App-Ids) { foreach ($v in [ProbeView]::Windows($id)) { if ($v.Value -eq 'Multitap') { [void][ProbeView]::ShowWindow($v.Key, 9); [void][ProbeView]::SetForegroundWindow($v.Key) } } }; Start-Sleep 1 }
  $said = [ordered]@{}; $null = Front-Desktop 'Multitap' 'the list'
  $null = Chord-There; $said.toDesktopMs = Front-Desktop 'Probe desktop' 'from the list'; Need-Keyboard -when 'from the list'; Need-KeysUp 'from the list'
  $null = Chord-There; $said.toListMs = Front-Desktop 'Multitap' 'to the list'; $null = In-Second { [Probe.Keys]::Hold(135, $true) }; Start-Sleep -Milliseconds 400; $onOne = [bool]([Probe.Held]::GetAsyncKeyState(135) -band 0x8000); $null = In-Second { [Probe.Keys]::Hold(135, $false) }; if ($onOne) { throw 'a key at the list went to the desktop' }; Need-KeysUp 'at the list'
  $null = Chord-There; $said.backMs = Front-Desktop 'Probe desktop' 'back from the list'; Need-Keyboard -when 'back from the list'; Need-KeysUp 'back from the list'
  # And again and again with a key right after it: the window comes while the three are still on their way up, and once in a while Alt stayed
  # down on the desktop (up to app 1.1.102).
  if ($back) { foreach ($i in 1..15) { $null = Chord-There; $null = Front-Desktop 'Multitap' "to the list, round $i"; $null = Chord-There; $null = Front-Desktop 'Probe desktop' "back, round $i"; $null = In-Second { [Probe.Keys]::Press(135, 0) }; Need-KeysUp "back, round $i" }; $said.rounds = 15 }
  $null = In-Second { foreach ($id in App-Ids) { foreach ($v in [ProbeView]::Windows($id)) { if ($v.Value -eq 'Multitap') { [void][ProbeView]::ShowWindow($v.Key, 7) } } } }; $said
} }
# come-back-keys-v1: back from another program of the PC the desktop has the keyboard it was left with, without a click, however its window
# came back. Until something is typed there Alt+Tab is still the PC's and leads away as it led there; then it is the desktop's.
function Alt-Tab { $null = In-Second { [Probe.Keys]::Hold(18, $true); Start-Sleep -Milliseconds 80; [Probe.Keys]::Hold(9, $true); Start-Sleep -Milliseconds 80; [Probe.Keys]::Hold(9, $false); Start-Sleep -Milliseconds 500; [Probe.Keys]::Hold(18, $false); Start-Sleep -Milliseconds 800 } }
function Front-App { [bool](In-Second { $w = [ProbeView]::GetForegroundWindow(); foreach ($id in App-Ids) { foreach ($v in [ProbeView]::Windows($id)) { if ($v.Key -eq $w) { 'yes' } } } }) }
function Key-Here { $null = In-Second { [Probe.Keys]::Hold(135, $true) }; Start-Sleep -Milliseconds 400; $down = [bool]([Probe.Held]::GetAsyncKeyState(135) -band 0x8000); $null = In-Second { [Probe.Keys]::Hold(135, $false) }; Start-Sleep -Milliseconds 300; $down }
if ($back) { Drag-Step 'comeBack' {
  $said = [ordered]@{}; $at = Folder-Free "$pc\after"
  $leave = { param($when) $null = In-Second { param($x, $y) Click $x $y; Start-Sleep -Milliseconds 800 } $at; if (Front-App) { throw "${when}: the desktop stayed in front" }; if (Key-Here) { throw "${when}: a key for another program went to the desktop" } }
  $null = In-Second { [void][ProbeView]::SetForegroundWindow((Session-Window)); Start-Sleep -Milliseconds 500; Click 700 620; Start-Sleep -Milliseconds 600 }; Need-Keyboard -when 'after a click'
  & $leave 'left'; Alt-Tab; $said.backMs = Front-Desktop 'Probe desktop' 'back by Alt+Tab'; Need-Keyboard -when 'back by Alt+Tab'; Need-KeysUp 'back by Alt+Tab'
  # There and away again, nothing typed between: neither the PC nor the desktop is left with a key down, and the desktop's windows stay as they are.
  & $leave 'left again'; $was = [ProbeView]::GetForegroundWindow(); Alt-Tab; $null = Front-Desktop 'Probe desktop' 'a second time'; Alt-Tab
  if (Front-App) { throw 'Alt+Tab did not lead away again' }; if ([ProbeView]::GetForegroundWindow() -ne $was) { throw 'the desktop switched its own windows' }; Need-KeysUp 'after leading away'
  # Something typed first: Alt+Tab is the desktop's, and its window stays in front.
  Alt-Tab; $null = Front-Desktop 'Probe desktop' 'a third time'; Need-Keyboard -when 'a third time'; Alt-Tab; if (-not (Front-App)) { throw 'Alt+Tab after a key was not the desktop''s' }
  $said.desktopMoved = [ProbeView]::GetForegroundWindow() -ne $was; if ($said.desktopMoved) { Alt-Tab }; Need-KeysUp 'after the desktop''s own'
  # Alt alone is the desktop's too: down and up there once it is let go of.
  & $leave 'left for Alt'; Alt-Tab; $null = Front-Desktop 'Probe desktop' 'for Alt'; $null = [Probe.Held]::GetAsyncKeyState(18); $null = In-Second { [Probe.Keys]::Press(18, 0); Start-Sleep -Milliseconds 300 }; Start-Sleep -Milliseconds 300
  $said.altSeen = [bool]([Probe.Held]::GetAsyncKeyState(18) -band 1); Need-KeysUp 'after Alt alone'; $null = In-Second { [Probe.Keys]::Press(27, 0) }
  # Minimized and restored, and brought to the front as the taskbar does.
  $null = In-Second { $w = Session-Window; [void][ProbeView]::ShowWindow($w, 6); Start-Sleep 2; [void][ProbeView]::ShowWindow($w, 9); [void][ProbeView]::SetForegroundWindow($w); Start-Sleep 1 }; $null = Front-Desktop 'Probe desktop' 'restored'; Need-Keyboard -when 'restored'
  & $leave 'left for the taskbar'; $null = In-Second { [void][ProbeView]::SetForegroundWindow((Session-Window)); Start-Sleep -Milliseconds 600 }; $null = Front-Desktop 'Probe desktop' 'from the taskbar'; Need-Keyboard -when 'from the taskbar'
  # Given back with the keys before the window was left: it stays with the PC until the desktop is asked for by its card.
  $null = In-Second { [Probe.Keys]::Chord(123, @(17, 18, 16)); Start-Sleep -Milliseconds 600 }; & $leave 'given back'; Alt-Tab; $null = Front-Desktop 'Probe desktop' 'given back'; if (Key-Here) { throw 'the keyboard came back though it had been given back' }
  $null = Chord-There; $null = Front-Desktop 'Multitap' 'to the list for the card'
  $said.card = In-Second { param($card) Start-Sleep 1; $null = Click-Words $apps $card 15; $asked = try { Wait-For 'the question' 3 { Find-Words $apps '^Connect to Probe desktop' } } catch { $null }; if ($asked) { $null = Click-Words $apps '^Connect$' 10; 'asked' } else { 'at once' } } @($card)
  $said.cardMs = Front-Desktop 'Probe desktop' 'from its card'; Start-Sleep -Milliseconds 500; Need-Keyboard -when 'from its card'; Need-KeysUp 'from its card'
  $null = In-Second { foreach ($f in @($shell.Windows())) { $f.Quit() }; foreach ($id in App-Ids) { foreach ($v in [ProbeView]::Windows($id)) { if ($v.Value -eq 'Multitap') { [void][ProbeView]::ShowWindow($v.Key, 7) } } } }
  # Minimized and restored, the window has the size it had before it filled the screen, and lies over where the second desktop's comes:
  # back to the size and the place that the next drags count on.
  $null = In-Second { $v = Session-Window; [void][ProbeView]::ShowWindow($v, 9); [void][ProbeView]::SetWindowPos($v, [IntPtr]::Zero, 0, 0, 1000, 760, 0x44); Start-Sleep 1 }
  $null = Wait-For 'the desktop in the first size again' 30 { [ProbeDrag]::Width -lt 1010 }; Start-Sleep 3; $null = In-Second { Click 700 620; Start-Sleep -Milliseconds 600 }; $said.map = Read-Map; $said
} }
if ($drags) { Drag-Step 'dragSecondOpen' {
  $null = Invoke-RestMethod -Method Post "$control/second"; $null = Wait-For 'the second desktop at the server' 10 { (Second-Says).connected }
  $said = In-Second {
    foreach ($id in App-Ids) { foreach ($v in [ProbeView]::Windows($id)) { if ($v.Value -eq 'Multitap') { [void][ProbeView]::ShowWindow($v.Key, 9); [void][ProbeView]::SetForegroundWindow($v.Key) } } }
    Start-Sleep 1; if (-not (Find-Words $apps '^Second desktop')) { $null = Click-Words $apps '^Refresh' 10 }
    $name = Wait-For 'the second desktop in the list' 20 { Find-Words $apps '^Second desktop' }; $r = $name.Current.BoundingRectangle
    # Its own button: the one nearest to its name.
    $best = $null; $near = 1e9; foreach ($id in App-Ids) { $of = New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::ProcessIdProperty), $id
      foreach ($w in [Windows.Automation.AutomationElement]::RootElement.FindAll([Windows.Automation.TreeScope]::Children, $of)) { foreach ($e in $w.FindAll([Windows.Automation.TreeScope]::Descendants, [Windows.Automation.Condition]::TrueCondition)) {
        if ($e.Current.Name -notmatch '^Stream$' -or $e.Current.BoundingRectangle.IsEmpty) { continue }; $b = $e.Current.BoundingRectangle; $far = [Math]::Abs($b.X - $r.X) + [Math]::Abs($b.Y - $r.Y); if ($far -lt $near) { $near = $far; $best = $b } } } }
    if (-not $best) { throw 'no button on the card of the second desktop' }; Click ([int]($best.X + $best.Width / 2)) ([int]($best.Y + $best.Height / 2))
    $null = Wait-For 'the question' 15 { Find-Words $apps '^Connect to Second desktop' }; Click-Words $apps '^Connect$' 10
  }
  $null = Wait-For 'both streams' 30 { @((Server-State).sessions | Where-Object { $_.attached -and $_.ready }).Count -eq 2 }
  # Its window over the lower right corner of the other one, reaching to where the PC's folder was.
  $place = In-Second {
    $w = Wait-For 'the window of the second desktop' 20 { foreach ($id in App-Ids) { foreach ($v in [ProbeView]::Windows($id)) { if ($v.Value -like 'Second desktop*') { return $v.Key } } } }; Start-Sleep 2
    foreach ($id in App-Ids) { foreach ($v in [ProbeView]::Windows($id)) { if ($v.Value -eq 'Multitap') { [void][ProbeView]::ShowWindow($v.Key, 7) } } }; foreach ($f in @($shell.Windows())) { $f.Quit() }
    [void][ProbeView]::ShowWindow($w, 9); [void][ProbeView]::SetWindowPos($w, [IntPtr]::Zero, 960, 420, 640, 470, 0x44); [void][ProbeView]::SetForegroundWindow($w); Start-Sleep 3
    $note = [ProbeView]::Amber($w); if ($note) { Click $note[0] $note[1]; Start-Sleep 1 }; Click 1280 760; Start-Sleep -Milliseconds 600; [ProbeView]::Frame($w)
  }
  $null = Wait-For 'the click at the second desktop' 10 { (Second-Says).inputs.button -ge 2 }; $script:both = $true
  # The folder of the first desktop keeps clear of that corner.
  $script:source = Open-Folder $desk 250 0 ([ProbeDrag]::Width - 250) ([int]([ProbeDrag]::Height * 0.5)); Start-Sleep 2; Save-Screen 'drag-second-open'; [ordered]@{ window = $place; size = (Second-Says).size -join 'x' }
} }
function Need-Both { if (-not $script:both) { throw 'the second desktop is not open' } }
if ($drags) { Drag-Step 'dragToSecond' {
  Need-Both; if (-not (Test-Path "$desk\two.txt")) { throw 'the file to drag is not on the desktop' }; Refresh-Folder $script:source
  $had = @((Second-Says).drops).Count; Drag-To (Item-Place $script:source 'two.txt') @(1280, 700) 'drag-to-second'; $said = Host-Found 1; $drop = Next-Drop $had 30; $same = Need-Same $drop $desk @('two.txt'); foreach ($k in $same.Keys) { $said[$k] = $same[$k] }
  Need-Free; if (-not (Test-Path "$desk\two.txt")) { throw 'the file is gone from the desktop' }; $said
} }
if ($drags) { Drag-Step 'dragTreeToSecond' { Need-Both; $had = @((Second-Says).drops).Count; Drag-To (Item-Place $script:source 'all') @(1280, 700) 'drag-tree-to-second'; $null = Host-Found 1; $drop = Next-Drop $had 240; Need-Free; Need-Same $drop $desk @('all') } }
if ($drags) { Drag-Step 'dragFromSecond' {
  Need-Both; $to = At-Pc (Free-Place $script:source); $script:let = Get-Date; $null = In-Second { param($x, $y) Click 1280 760; Start-Sleep -Milliseconds 400; [ProbeDrag]::Take(1200, 700, $x, $y); Start-Sleep -Milliseconds 500 } $to; Save-Screen 'drag-from-second'; In-Second { [ProbeDrag]::Release() }
  $said = [ordered]@{ files = 0 }; foreach ($file in (Second-Says).files) { $at = Join-Path $desk $file.path.Replace('/', '\'); $null = Wait-For "$at from the other desktop" 60 { (Test-Path -LiteralPath $at) -and (Get-Item -LiteralPath $at).Length -eq $file.size -and [ProbeFiles]::Hash($at) -eq (Short-Hash $file.sha256) }; $said.files++ }
  $said.thereMs = [int]((Get-Date) - $script:let).TotalMilliseconds; $said.marked = @(foreach ($top in (Second-Says).files | ForEach-Object { $_.path.Split('/')[0] } | Sort-Object -Unique) { Need-Marks "$desk\$top" (Join-Path $bin 'MultitapHost.exe') '1.1.115' }) -join ', '
  Need-Free; $said.ends = (Second-Says).ends -join ' '; if ((Second-Says).ends[-1] -ne 'dropped') { throw "the drag ended as $($said.ends)" }; $said
} }
# The same names once more, where they are by now: Windows asks what to do with them. As long as it asks nothing is on its way, and
# the app says nothing of the kind. (Until app 1.1.102 it said "copying" for a moment, and then, when nothing had been copied before,
# that it was done, over the question.) Answered, the files come.
$answers = '^(Yes|Copy and Replace|Replace the files? in the destination)'
# Windows asks with one of several windows, by its version and by what exists there; and where it asks for each name, one after another.
function Question {
  # (Its window belongs to the folder's one: among the children of the whole screen it is not found.)
  foreach ($handle in [ProbeNotice]::Open('#32770', 'OperationStatusWindow')) {
    $w = [Windows.Automation.AutomationElement]::FromHandle($handle); $yes = $w.FindAll([Windows.Automation.TreeScope]::Descendants, [Windows.Automation.Condition]::TrueCondition) | Where-Object { $_.Current.Name -match $answers -and -not $_.Current.BoundingRectangle.IsEmpty } | Select-Object -First 1
    if ($yes) { return [pscustomobject]@{ window = $handle; yes = $yes; words = "$($w.Current.Name): $($yes.Current.Name)" } }
  }
}
if ($back) { Drag-Step 'dragAgainFromSecond' {
  Need-Both; $files = (Second-Says).files; $at = { param($file) Join-Path $desk $file.path.Replace('/', '\') }
  foreach ($file in $files) { $place = & $at $file; $null = New-Item -ItemType Directory -Force (Split-Path $place); [IO.File]::WriteAllText($place, 'what was there before') }
  # (Higher than before: with what the last step brought, a new Explorer's rows leave no free place in it.)
  $script:source = Open-Folder $desk 250 0 ([ProbeDrag]::Width - 250) ([int]([ProbeDrag]::Height * 0.75)); Refresh-Folder $script:source; Start-Sleep 1; $free = Free-Place $script:source; Need-Top $script:source $free; $had = @((Second-Says).ends).Count; $to = At-Pc $free; $script:let = Get-Date
  $said = [ordered]@{ notice = @(In-Second { param($x, $y) Click 1280 760; Start-Sleep -Milliseconds 400; [ProbeDrag]::Take(1200, 700, $x, $y); Start-Sleep -Milliseconds 500; [ProbeDrag]::Release(); Watch-Said 10 } $to | Where-Object { $_ }); questions = @() }
  Save-Screen 'drag-again-asked'; if (-not (Question)) { throw "Windows does not ask about the names that exist ($($said | ConvertTo-Json -Compress))" }
  foreach ($file in $files) { if ((Get-Item -LiteralPath (& $at $file)).Length -ne 21) { throw "$($file.path) changed before the question was answered" } }
  # (The folder's window stays on top of everything here, also of the question.)
  $script:let = Get-Date; $there = { param($file) $place = & $at $file; (Get-Item -LiteralPath $place).Length -eq $file.size -and [ProbeFiles]::Hash($place) -eq (Short-Hash $file.sha256) }
  while ($left = @($files | Where-Object { -not (& $there $_) })) {
    if (((Get-Date) - $script:let).TotalSeconds -gt 60) { throw "$(@($left | ForEach-Object path) -join ', ') did not come after the answers ($($said | ConvertTo-Json -Compress))" }
    $q = Question; if (-not $q) { Start-Sleep -Milliseconds 300; continue }
    $said.questions += $q.words; [void][ProbeView]::SetWindowPos($q.window, [IntPtr](-1), 0, 0, 0, 0, 0x43); Start-Sleep -Milliseconds 500
    $r = $q.yes.Current.BoundingRectangle; Click ([int]($r.X + [Math]::Min(60, $r.Width / 2))) ([int]($r.Y + $r.Height / 2)); Start-Sleep 1
  }
  $said.thereMs = [int]((Get-Date) - $script:let).TotalMilliseconds; Need-Free; $said.ends = @((Second-Says).ends | Select-Object -Skip $had) -join ' '
  if (@($said.notice)) { throw "the app spoke of a transfer while Windows asked ($($said | ConvertTo-Json -Compress))" }; $said
} }
if ($next) { Drag-Step 'nextDesktop' {
  Need-Both; $null = In-Second { Click 1280 760; Start-Sleep -Milliseconds 600 }; $said = [ordered]@{}
  $null = Front-Desktop 'Second desktop' 'after a click'; Need-Keyboard -OnTwo -when 'after a click'
  $null = Chord-There; $said.firstMs = Front-Desktop 'Probe desktop' 'after the keys'; Need-Keyboard -when 'after the keys'; Need-KeysUp 'after the keys'; Save-Screen 'next-first'
  $null = Chord-There; $said.secondMs = Front-Desktop 'Second desktop' 'after the keys again'; Need-Keyboard -OnTwo -when 'after the keys again'; Need-KeysUp 'after the keys again'
  # The three held down, Tab twice, and a third time as fast as a hand can: round two windows, that ends at the first one.
  $null = In-Second { foreach ($k in 17, 18, 16) { [Probe.Keys]::Hold($k, $true) }; foreach ($pause in 400, 60, 0) { [Probe.Keys]::Hold(9, $true); Start-Sleep -Milliseconds 40; [Probe.Keys]::Hold(9, $false); Start-Sleep -Milliseconds $pause }; foreach ($k in 16, 18, 17) { [Probe.Keys]::Hold($k, $false) } }
  Start-Sleep 1; $null = Front-Desktop 'Probe desktop' 'after three Tabs'; Need-Keyboard -when 'after three Tabs'; Need-KeysUp 'after three Tabs'
  # Ctrl kept down after the switch belongs to the desktop that is in front now.
  $null = In-Second { foreach ($k in 17, 18, 16, 9) { [Probe.Keys]::Hold($k, $true) }; foreach ($k in 9, 16, 18) { [Probe.Keys]::Hold($k, $false) }; Start-Sleep 1; [Probe.Keys]::Press(135, 0) }
  $null = Front-Desktop 'Second desktop' 'with Ctrl held'; $null = In-Second { [Probe.Keys]::Hold(17, $false) }; Start-Sleep -Milliseconds 400; Need-KeysUp 'after Ctrl was let go'
  # From a window that gave the keyboard back to the PC (Ctrl+Alt+Shift+F12): the same keys, and the next one takes the keyboard.
  $null = In-Second { [Probe.Keys]::Chord(123, @(17, 18, 16)) }; Start-Sleep 1; $had = Second-Keys; $null = In-Second { [Probe.Keys]::Press(135, 0) }; Start-Sleep -Milliseconds 400; if ((Second-Keys) -ne $had) { throw 'the keyboard was not given back to the PC' }
  $null = Chord-There; $said.freeMs = Front-Desktop 'Probe desktop' 'without the keyboard'; Need-Keyboard -when 'without the keyboard'; Need-KeysUp 'without the keyboard'
  # Alt down last and up last: Windows takes an Alt alone for the way into a window's menu.
  $null = In-Second { [Probe.Keys]::Chord(123, @(17, 18, 16)); Start-Sleep 1; foreach ($k in 17, 16, 18, 9) { [Probe.Keys]::Hold($k, $true) }; foreach ($k in 9, 16, 17, 18) { [Probe.Keys]::Hold($k, $false) } }
  $said.altLastMs = Front-Desktop 'Second desktop' 'with Alt last'; Need-Keyboard -OnTwo -when 'with Alt last'; Need-KeysUp 'with Alt last'
  # From full screen and back into it.
  $null = In-Second { $w = [ProbeView]::GetForegroundWindow(); [void][ProbeView]::ShowWindow($w, 3); Start-Sleep 4 }; Save-Screen 'next-full'; $null = Chord-There; $said.fromFullMs = Front-Desktop 'Probe desktop' 'from full screen'; Need-Keyboard -when 'from full screen'
  $null = Chord-There; $said.toFullMs = Front-Desktop 'Second desktop' 'back in full screen'; Need-Keyboard -OnTwo -when 'back in full screen'
  if (-not (In-Second { [ProbeView]::FullScreen([ProbeView]::GetForegroundWindow()) })) { throw 'full screen was left by the switch' }; $null = In-Second { [Probe.Keys]::Chord(123, @(17, 18, 16)); Start-Sleep 2 }; Need-KeysUp 'at the end'; $said
} }
Drag-Step 'dragEnd' {
  # What the app wrote down: every drag that ended on the PC (stage 2) and the ones that ended nowhere (3).
  $from = $began.ToUniversalTime().ToString('yyyy-MM-ddTHH:mm:ss.fffZ'); $rows = Wait-For 'the drags in the app''s own record' 90 { $v = @(Invoke-RestMethod "$control/events" | ForEach-Object { $_ } | Where-Object { $_.event -eq 'clipboard' -and $_.values.action -eq 16 -and [string]::CompareOrdinal($_.time, $from) -ge 0 }); if ($v.Count -ge 9) { , $v } }
  $crash = @(Get-WinEvent -FilterHashtable @{ LogName = 'Application'; Id = 1000, 1002; StartTime = $began } -ErrorAction SilentlyContinue | Where-Object { $_.Message -match 'Multitap|explorer' }); if ($crash) { throw "a program ended: $($crash[0].Message -replace '\s+', ' ')" }
  (@($rows | ForEach-Object { "$($_.values.stage) in $($_.values.elapsedMs) ms" }) -join ', ')
}
End-Second
