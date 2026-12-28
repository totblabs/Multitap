# Does the app's main window come to the front by itself while the window of a desktop is used? (run.ps1 -Behind; one way of asking for
# the keyboard in a window that is behind makes Windows raise it.) Every change of the window in front is written down as Windows tells
# it, with what was going on. The main window lies behind the desktop's and is partly seen.
# rest: nothing is touched for 7 minutes; list: the list changes, the connection is cut and is away; pointer: the mouse moves and its
# wheel turns over the main window; play: clicks and keys in the picture, drags that end over the main window; others: windows of
# another program come to the front and go again (passer.ps1), the Start menu too; second: the same with two desktops open; full: the
# same with the first of the two in full screen; screen: one desktop, in full screen itself. Each ends with one click beside the
# desktop's window, on the main window: that has to bring it to the front, or this test sees nothing.
Add-Type -TypeDefinition @'
using System; using System.Collections.Generic; using System.Runtime.InteropServices; using System.Text; using System.Threading;
public static class ProbeFronts {
  delegate void Proc(IntPtr hook, uint what, IntPtr window, int part, int child, uint thread, uint time);
  [StructLayout(LayoutKind.Sequential)] struct Msg { public IntPtr window; public uint message; public IntPtr w, l; public uint time; public int x, y; public uint more; }
  [DllImport("user32.dll")] static extern IntPtr SetWinEventHook(uint from, uint to, IntPtr module, Proc proc, uint process, uint thread, uint flags);
  [DllImport("user32.dll")] static extern int GetMessage(out Msg message, IntPtr window, uint from, uint to);
  [DllImport("user32.dll")] static extern IntPtr GetAncestor(IntPtr window, uint which);
  [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr window, out uint process);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetWindowTextW(IntPtr window, StringBuilder text, int size);
  static readonly List<string> rows = new List<string>(); static Proc keep;
  static void Happened(IntPtr hook, uint what, IntPtr window, int part, int child, uint thread, uint time) {
    uint of; GetWindowThreadProcessId(window, out of); var name = "?"; try { name = System.Diagnostics.Process.GetProcessById((int)of).ProcessName; } catch (Exception) { }
    var title = new StringBuilder(100); GetWindowTextW(GetAncestor(window, 2), title, 100);
    lock (rows) rows.Add(DateTime.UtcNow.ToString("HH:mm:ss.fff") + (what == 3 ? " front " : " focus ") + name + " \"" + title + "\"");
  }
  public static void Watch(int app) {
    var thread = new Thread(() => { keep = Happened; SetWinEventHook(3, 3, IntPtr.Zero, keep, 0, 0, 0); SetWinEventHook(0x8005, 0x8005, IntPtr.Zero, keep, (uint)app, 0, 0); Msg m; while (GetMessage(out m, IntPtr.Zero, 0, 0) > 0) { } });
    thread.IsBackground = true; thread.Start();
  }
  // The windows of a program that belong to another of its windows: Windows raises that one along with them.
  delegate bool Each(IntPtr window, IntPtr value);
  [DllImport("user32.dll")] static extern bool EnumWindows(Each each, IntPtr value);
  [DllImport("user32.dll")] static extern IntPtr GetWindow(IntPtr window, uint which);
  [DllImport("user32.dll")] static extern bool IsWindowVisible(IntPtr window);
  [DllImport("user32.dll", CharSet = CharSet.Unicode)] static extern int GetClassNameW(IntPtr window, StringBuilder text, int size);
  static string Title(IntPtr window) { var t = new StringBuilder(100); GetWindowTextW(window, t, 100); return t.ToString(); }
  public static string[] Owned(int app) {
    var all = new List<string>(); EnumWindows((w, _) => { uint of; GetWindowThreadProcessId(w, out of); var owner = GetWindow(w, 4); if (of == app && owner != IntPtr.Zero) { var c = new StringBuilder(100); GetClassNameW(w, c, 100); all.Add(c + " \"" + Title(w) + "\" of \"" + Title(owner) + "\"" + (IsWindowVisible(w) ? " shown" : "")); } return true; }, IntPtr.Zero); return all.ToArray();
  }
  public static string[] Take() { lock (rows) { var all = rows.ToArray(); rows.Clear(); return all; } }
}
'@
# Smaller pictures than the other tests keep: these are looked at, not measured.
function Save-Screen([string]$name) { try { $b = [Drawing.Rectangle]::new(0, 0, [Probe.Mouse]::GetSystemMetrics(0), [Probe.Mouse]::GetSystemMetrics(1)); $image = New-Object Drawing.Bitmap $b.Width, $b.Height; $g = [Drawing.Graphics]::FromImage($image); $g.CopyFromScreen($b.Location, [Drawing.Point]::Empty, $b.Size); $image.Save((Join-Path $Out "$name.jpg"), [Drawing.Imaging.ImageFormat]::Jpeg); $g.Dispose(); $image.Dispose() } catch { "screen $name not saved: $_" } }
$script:mainWindow = foreach ($id in App-Ids) { foreach ($w in [ProbeView]::Windows($id)) { if ($w.Value -eq 'Multitap') { $w.Key } } }
$script:deskWindow = Session-Window
function In-Front { $w = [ProbeView]::GetForegroundWindow(); if ($w -eq $script:mainWindow) { 'main window' } elseif ($w -eq $script:deskWindow) { 'desktop' } else { "another window ($(Front))" } }
# Which of the app's windows lies highest, in front or not: EnumWindows tells them from the top.
function Highest { foreach ($id in App-Ids) { foreach ($w in [ProbeView]::Windows($id)) { if ($w.Key -eq $script:mainWindow) { return 'main window' }; if ($w.Key -eq $script:deskWindow) { return 'desktop' } } } }
# What went on in this time, and which windows came to the front or took the keyboard meanwhile. over: turns after which the main window
# lay over the desktop's, also without the keyboard.
# -May: a change is what this part is about; anywhere else one is the fault this looks for.
function Watch-Fronts([string]$what, [int]$seconds, [scriptblock]$once, [switch]$May) {
  $null = [ProbeFronts]::Take(); $before = In-Front; $watch = [Diagnostics.Stopwatch]::StartNew(); $turns = 0; $over = 0
  while ($watch.Elapsed.TotalSeconds -lt $seconds) { & $once; $turns++; if ((Highest) -ne 'desktop') { $over++ } }
  Start-Sleep -Milliseconds 300; $rows = @([ProbeFronts]::Take()); $row = [ordered]@{ what = $what; seconds = [int]$watch.Elapsed.TotalSeconds; turns = $turns; over = $over; before = $before; after = In-Front; changes = $rows }
  if (-not $May -and ($rows -match ' front ' -or $over -or $row.after -ne 'desktop')) { throw "the desktop did not stay in front: $($row | ConvertTo-Json -Compress -Depth 4)" }; $row
}
App-Step 'behindPlaces' {
  $room = [Windows.Forms.Screen]::PrimaryScreen.WorkingArea; $w = [int]($room.Width * 0.95); $h = [int]($room.Height * 0.95)
  # Neither is brought to the front by this (SWP_NOACTIVATE, SWP_NOZORDER).
  [void][ProbeView]::SetWindowPos($script:mainWindow, [IntPtr]::Zero, $room.X, $room.Y, $w, $h, 0x14)
  [void][ProbeView]::SetWindowPos($script:deskWindow, [IntPtr]::Zero, $room.X + [int]($w * 0.45), $room.Y + [int]($h * 0.3), [int]($w * 0.5), [int]($h * 0.6), 0x14); Start-Sleep 3
  $p = Moving 'the picture in its place' 15; Click ([int]($p.x + $p.width / 2)) ([int]($p.y + $p.height / 2)); Start-Sleep 1; Save-Screen 'behind-start'
  [ProbeFronts]::Watch((App-Ids | Select-Object -First 1)); Start-Sleep 1
  [ordered]@{ room = "$($room.Width)x$($room.Height)"; main = [ProbeView]::Frame($script:mainWindow); desktop = [ProbeView]::Frame($script:deskWindow); picture = $p; front = In-Front; owned = @([ProbeFronts]::Owned((App-Ids | Select-Object -First 1))) }
} -Needed
$m = @([ProbeView]::Frame($script:mainWindow) -split '[, x]' | ForEach-Object { [int]$_ }); $d = @([ProbeView]::Frame($script:deskWindow) -split '[, x]' | ForEach-Object { [int]$_ })
$chance = New-Object Random 7
switch ($Behind) {
  'rest' { App-Step 'behindRest' { Watch-Fronts 'nothing is touched' 420 { Start-Sleep 1 } } }
  'list' {
    App-Step 'behindList' { Watch-Fronts 'a desktop of the list comes and goes' 150 { Act second; Start-Sleep 5; Act secondaway; Start-Sleep 5 } }
    App-Step 'behindCut' { Watch-Fronts 'the connection is cut and comes back' 100 { Act cut; Start-Sleep 10 } }
    App-Step 'behindOutage' { Watch-Fronts 'away for 6 s' 60 { Act refuse; Act cut; Start-Sleep 6; Act accept; Start-Sleep 14 } }
  }
  'pointer' {
    # The part of the main window that is seen: left of the desktop's window, and above it.
    App-Step 'behindPointer' { Watch-Fronts 'the pointer moves over the main window' 120 { foreach ($n in 1..40) { $x = $m[0] + 12 + $chance.Next($d[0] - $m[0] - 24); $y = $m[1] + 12 + $chance.Next($m[3] - 40); foreach ($i in 1..12) { [void][Probe.Mouse]::SetCursorPos($x + $i * 3, $y + $i); Start-Sleep -Milliseconds 8 } } } }
    App-Step 'behindWheel' { Watch-Fronts 'the wheel turns over the main window' 60 { [void][Probe.Mouse]::SetCursorPos($m[0] + 40 + $chance.Next($d[0] - $m[0] - 80), $m[1] + 100 + $chance.Next($m[3] - 200)); foreach ($i in 1..6) { [Probe.Mouse]::mouse_event(0x800, 0, 0, $(if ($chance.Next(2)) { 120 } else { [uint32]4294967176 }), [UIntPtr]::Zero); Start-Sleep -Milliseconds 60 } } }
    App-Step 'behindInOut' { Watch-Fronts 'the pointer goes in and out of the picture' 90 { $y = $d[1] + 100 + $chance.Next($d[3] - 200); foreach ($x in ($d[0] + 60)..($d[0] - 60)) { [void][Probe.Mouse]::SetCursorPos($x, $y); if (-not ($x % 4)) { Start-Sleep -Milliseconds 5 } }; foreach ($x in ($d[0] - 60)..($d[0] + 60)) { [void][Probe.Mouse]::SetCursorPos($x, $y); if (-not ($x % 4)) { Start-Sleep -Milliseconds 5 } } } }
  }
  'play' {
    $p = Picture
    App-Step 'behindPlay' { Watch-Fronts 'clicks and keys in the picture' 150 {
      [void][Probe.Mouse]::SetCursorPos($p.x + 10 + $chance.Next($p.width - 20), $p.y + 60 + $chance.Next($p.height - 80)); $right = $chance.Next(3) -eq 0
      [Probe.Mouse]::mouse_event($(if ($right) { 8 } else { 2 }), 0, 0, 0, [UIntPtr]::Zero); Start-Sleep -Milliseconds 40; [Probe.Mouse]::mouse_event($(if ($right) { 16 } else { 4 }), 0, 0, 0, [UIntPtr]::Zero)
      $key = @(87, 65, 83, 68, 32, 16, 17, 9, 27, 49, 50, 82, 112, 114)[$chance.Next(14)]; [Probe.Keys]::Hold($key, $true); Start-Sleep -Milliseconds 90; [Probe.Keys]::Hold($key, $false)
      # Alt+Tab, Alt alone and the Windows key are the desktop's while its window has the keyboard.
      if ($chance.Next(12) -eq 0) { [Probe.Keys]::Press(9, 18) }; if ($chance.Next(12) -eq 0) { [Probe.Keys]::Press(18, 0) }; if ($chance.Next(20) -eq 0) { [Probe.Keys]::Press(91, 0) }
    } }
    App-Step 'behindDrag' { Watch-Fronts 'a drag that begins in the picture and ends over the main window' 60 {
      $y = $p.y + 60 + $chance.Next($p.height - 120); [void][Probe.Mouse]::SetCursorPos($p.x + 80, $y); [Probe.Mouse]::mouse_event(2, 0, 0, 0, [UIntPtr]::Zero)
      foreach ($x in ($p.x + 80)..($d[0] - 80)) { [void][Probe.Mouse]::SetCursorPos($x, $y); if (-not ($x % 6)) { Start-Sleep -Milliseconds 5 } }
      # The other button as well, while the first is still held.
      [Probe.Mouse]::mouse_event(8, 0, 0, 0, [UIntPtr]::Zero); Start-Sleep -Milliseconds 40; [Probe.Mouse]::mouse_event(16, 0, 0, 0, [UIntPtr]::Zero); [Probe.Mouse]::mouse_event(4, 0, 0, 0, [UIntPtr]::Zero); Start-Sleep -Milliseconds 300
    } }
  }
}
if ($Behind -in 'others', 'second', 'full', 'screen') {
  # Windows lets a program take the front only after it was used; here any may (a machine that is thrown away).
  Add-Type -Namespace Probe -Name Front -MemberDefinition '[DllImport("user32.dll")] static extern bool SystemParametersInfo(uint what, uint number, IntPtr value, uint flags); public static bool Free() { return SystemParametersInfo(0x2001, 0, IntPtr.Zero, 2); }'
  Write-Host "       any program may take the front: $([Probe.Front]::Free())"
  # The desktop has the keyboard, by a click in its picture where nothing lies over it.
  function To-Desk { $f = @([ProbeView]::Frame($script:deskWindow) -split '[, x]' | ForEach-Object { [int]$_ }); if ((In-Front) -ne 'desktop') { [void][ProbeView]::SetForegroundWindow($script:deskWindow); Start-Sleep -Milliseconds 400 }; Click ($f[0] + $f[2] - 70) ($f[1] + $f[3] - 70); Start-Sleep -Milliseconds 700 }
  function Click-At-Start { $button = Wait-For 'the Start button' 5 { Find-Start }; $r = $button.Current.BoundingRectangle; Click ([int]($r.X + $r.Width / 2)) ([int]($r.Y + $r.Height / 2)) }
  function Find-Start { foreach ($bar in [Windows.Automation.AutomationElement]::RootElement.FindAll([Windows.Automation.TreeScope]::Children, (New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::ClassNameProperty), 'Shell_TrayWnd'))) { $bar.FindFirst([Windows.Automation.TreeScope]::Descendants, (New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::NameProperty), 'Start')) } }
  # Each way three times. (A desktop in full screen covers the taskbar: a click there would only meet that desktop.) A round is written down at once; the step fails when the main window came to the front meanwhile, or lay over the desktop's after one.
  function Others {
    $bad = @(); $rounds = 0
    foreach ($how in @('close', 'exit', 'hide', 'minimise', 'dialog', 'tool', 'overlay', 'snip', 'clicked', 'snipping') + @(if ($Behind -in 'others', 'second') { 'start', 'taskbar' })) { foreach ($round in 1..3) {
      To-Desk; $null = [ProbeFronts]::Take(); $before = In-Front; $said = $null
      switch ($how) {
        'start' { Click-At-Start; Start-Sleep -Milliseconds 1500; [Probe.Keys]::Press(27, 0); Start-Sleep -Milliseconds 1200 }
        'taskbar' { Click 300 ([Windows.Forms.Screen]::PrimaryScreen.Bounds.Bottom - 20); Start-Sleep -Milliseconds 1200 }
        # Windows' own: its window goes, the screen is dimmed a moment later, Esc brings its window back.
        'snipping' {
          $tool = "$env:SystemRoot\System32\SnippingTool.exe"; if (-not (Test-Path $tool)) { $said = 'no Snipping Tool here'; break }
          $p = Start-Process $tool -PassThru; Start-Sleep 3; $said = "front $(Front)"; [Probe.Keys]::Press(78, 18); Start-Sleep 2; $said += ", new $(Front)"; if ($round -eq 1) { Save-Screen 'over-snipping' }
          [Probe.Keys]::Press(27, 0); Start-Sleep 1; Get-Process SnippingTool, ScreenClippingHost -ErrorAction SilentlyContinue | Stop-Process -Force; Start-Sleep 1
        }
        default {
          $p = Start-Process powershell -ArgumentList '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$(Join-Path $here 'passer.ps1')`"", '-How', $how, '-X', 1100, '-Y', 60 -WindowStyle Hidden -PassThru
          if ($how -eq 'clicked') { try { $null = Wait-For 'the window of the other program' 15 { @([ProbeView]::Windows($p.Id)).Count }; Start-Sleep -Milliseconds 500; Click 1200 130 } catch { $said = "$_" } }
          if (-not $p.WaitForExit(25000)) { $p.Kill(); $said = 'did not end by itself' }; Start-Sleep -Milliseconds 300
        }
      }
      $row = [ordered]@{ how = $how; round = $round; before = $before; after = In-Front; highest = Highest; changes = @([ProbeFronts]::Take() | Where-Object { $_ -match ' front ' } | ForEach-Object { $_ -replace ' front ', ' ' }) }; if ($said) { $row.said = $said }
      Write-Host "       $($row | ConvertTo-Json -Compress -Depth 4)"; $rounds++
      if ($row.highest -ne 'desktop' -or $row.changes -match 'Multitap "Multitap"$') { $bad += "$how $round"; Save-Screen "over-$how-$round" }
    } }
    # The search box of the taskbar may still be open: a click beside the desktop would only close it.
    To-Desk; if ($bad) { throw "the main window came up with: $($bad -join ', ')" }; "$rounds times, the desktop on top each time"
  }
  # As when several desktops are open: the one in front was opened last, from the main window, and the first lies behind both.
  # full: the first one is in full screen there.
  if ($Behind -eq 'screen') { App-Step 'behindScreen' { [void][ProbeView]::PostMessage($script:deskWindow, 0x112, [IntPtr]0xF030, [IntPtr]::Zero); Start-Sleep 4; Save-Screen 'behind-screen'; [ordered]@{ desktop = [ProbeView]::Frame($script:deskWindow); front = In-Front; highest = Highest } } -Needed }
  if ($Behind -in 'second', 'full') { App-Step 'behindSecond' {
    $first = $script:deskWindow; if ($Behind -eq 'full') { [void][ProbeView]::PostMessage($first, 0x112, [IntPtr]0xF030, [IntPtr]::Zero); Start-Sleep 4; Save-Screen 'behind-full' }
    Act second; [void][ProbeView]::SetForegroundWindow($script:mainWindow); Start-Sleep 1; $f = @([ProbeView]::Frame($script:mainWindow) -split '[, x]' | ForEach-Object { [int]$_ }); Click ($f[0] + 500) ($f[1] + 14)
    function Streams { @(foreach ($id in App-Ids) { $of = New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::ProcessIdProperty), $id; foreach ($w in [Windows.Automation.AutomationElement]::RootElement.FindAll([Windows.Automation.TreeScope]::Children, $of)) { $w.FindAll([Windows.Automation.TreeScope]::Descendants, (New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::NameProperty), 'Stream')) } }) | Sort-Object { $_.Current.BoundingRectangle.Y }, { $_.Current.BoundingRectangle.X } }
    # Its card has another shape until the Host has answered: the button is looked for again once it stands. (The card of a desktop in full
    # screen has other words on it.)
    $null = Wait-For 'the second desktop to be ready' 20 { @(Streams).Count -ge $(if ($Behind -eq 'full') { 1 } else { 2 }) }; Start-Sleep 3; $r = @(Streams)[-1].Current.BoundingRectangle; Save-Screen 'behind-cards'
    Click ([int]($r.X + $r.Width / 2)) ([int]($r.Y + $r.Height / 2)); Start-Sleep 1; Save-Screen 'behind-asked'; $null = Wait-For "the question (clicked at $([int]($r.X + $r.Width / 2)),$([int]($r.Y + $r.Height / 2)))" 15 { Find-Words $apps '^Connect to Second desktop' }; $null = Click-Words $apps '^Connect$' 10
    $script:deskWindow = Wait-For 'the window of the second desktop' 20 { foreach ($id in App-Ids) { foreach ($w in [ProbeView]::Windows($id)) { if ($w.Value -like 'Second desktop*') { $w.Key } } } }; Start-Sleep 3
    [void][ProbeView]::SetWindowPos($script:deskWindow, [IntPtr]::Zero, $d[0], $d[1], $d[2], $d[3], 0x14); Start-Sleep 3; Save-Screen 'behind-two'
    [ordered]@{ first = [ProbeView]::Frame($first); second = [ProbeView]::Frame($script:deskWindow); front = In-Front; highest = Highest }
  } -Needed }
  App-Step 'behindOthers' { Others }
}
if ($Behind -eq 'screen') { App-Step 'behindWindowAgain' { [void][ProbeView]::PostMessage($script:deskWindow, 0x312, [IntPtr]4312, [IntPtr]::Zero); Start-Sleep 4; if ([ProbeView]::Frame($script:deskWindow) -ne ($d[0..1] -join ',') + ' ' + ($d[2..3] -join 'x')) { throw "the desktop's window is now $([ProbeView]::Frame($script:deskWindow))" }; In-Front } }
App-Step 'behindControl' {
  Save-Screen 'behind-end'; $row = @(Watch-Fronts 'one click just beside the desktop, on the main window' 1 { Click ($d[0] - 6) ($d[1] + 200); Start-Sleep 1 } -May); Save-Screen 'behind-clicked'
  # The main window is the larger one here: it covers the desktop's whole window now.
  if ($row[0].after -ne 'main window') { throw "the click brought $($row[0].after) to the front: this test sees nothing" }; $row[0]
}
