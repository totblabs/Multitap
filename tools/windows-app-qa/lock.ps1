# The mouse lock of the Windows app as a hand uses it (run.ps1, from app 1.1.107 on). The stand-in desktop has a mouse of its own
# (tools/android-device-qa/pointer-host.mjs): the pointer stays this PC's own, shown and kept inside the picture, and every place, click
# and wheel turn arrives exactly where it is seen. While a program at the desktop hides its cursor, movement arrives instead, count for
# count. Then what ends the lock: its keys, another window in front, a window made small; and what does not: a connection that is cut.
Add-Type @'
using System; using System.Collections.Generic; using System.Diagnostics; using System.Runtime.InteropServices; using System.Threading;
public static class ProbeLock {
  [StructLayout(LayoutKind.Sequential)] struct Rect { public int Left, Top, Right, Bottom; }
  [StructLayout(LayoutKind.Sequential)] struct Point { public int X, Y; }
  [StructLayout(LayoutKind.Sequential)] struct Info { public int Size, Flags; public IntPtr Cursor; public Point At; }
  [StructLayout(LayoutKind.Sequential)] struct Icon { public int IsIcon, X, Y; public IntPtr Mask, Colour; }
  [StructLayout(LayoutKind.Sequential)] struct Bitmap { public int Type, Width, Height, Stride; public short Planes, Bits; public IntPtr Data; }
  [DllImport("user32.dll")] static extern bool GetClipCursor(out Rect rect);
  [DllImport("user32.dll")] static extern bool GetCursorInfo(ref Info info);
  [DllImport("user32.dll")] static extern bool GetCursorPos(out Point at);
  [DllImport("user32.dll")] static extern bool GetIconInfo(IntPtr icon, out Icon info);
  [DllImport("gdi32.dll")] static extern int GetObject(IntPtr handle, int size, out Bitmap bitmap);
  [DllImport("gdi32.dll")] static extern bool DeleteObject(IntPtr handle);
  [DllImport("user32.dll")] static extern void mouse_event(uint flags, int x, int y, int data, UIntPtr extra);
  // Where the pointer may go: left, top, right, bottom.
  public static int[] Clip() { Rect r; GetClipCursor(out r); return new[] { r.Left, r.Top, r.Right, r.Bottom }; }
  public static int[] At() { Point p; GetCursorPos(out p); return new[] { p.X, p.Y }; }
  static Info Now() { var i = new Info(); i.Size = Marshal.SizeOf(typeof(Info)); GetCursorInfo(ref i); return i; }
  public static bool Shown() { var i = Now(); return i.Cursor != IntPtr.Zero && (i.Flags & 1) != 0; }
  [DllImport("user32.dll")] static extern int GetSystemMetrics(int index);
  public static string Said() { var i = Now(); return "flags " + i.Flags + (i.Cursor == IntPtr.Zero ? ", no cursor" : ", " + Shape()) + " at " + i.At.X + "," + i.At.Y + (GetSystemMetrics(19) != 0 ? "" : ", no mouse"); }
  // The size of the cursor that is shown.
  public static string Shape() {
    Icon icon; if (!GetIconInfo(Now().Cursor, out icon)) return "none"; Bitmap b; GetObject(icon.Colour != IntPtr.Zero ? icon.Colour : icon.Mask, Marshal.SizeOf(typeof(Bitmap)), out b);
    if (icon.Colour != IntPtr.Zero) DeleteObject(icon.Colour); DeleteObject(icon.Mask); return b.Width + "x" + b.Height;
  }
  // One movement of the mouse, as its counts.
  public static void Push(int x, int y) { mouse_event(1, x, y, 0, UIntPtr.Zero); }
  public static void Wheel(int units) { mouse_event(0x800, 0, 0, units, UIntPtr.Zero); }
  public static void Left(bool down) { mouse_event(down ? 2u : 4u, 0, 0, 0, UIntPtr.Zero); }
  // A hand's stroke: a report every 4 ms along a curve that comes back near its start. What it adds up to.
  public static int[] Stroke(int reports, int reach) {
    int x = 0, y = 0; var watch = Stopwatch.StartNew();
    for (int n = 0; n < reports; n++) { double a = n * 2 * Math.PI / reports; int dx = (int)Math.Round(reach * Math.Cos(a)), dy = (int)Math.Round(reach * Math.Sin(a * 2)); x += dx; y += dy; Push(dx, dy); while (watch.ElapsedMilliseconds < (n + 1) * 4) Thread.Sleep(1); }
    return new[] { x, y };
  }
}
'@
$lockKeys = { foreach ($k in 17, 16, 18) { [Probe.Keys]::Hold($k, $true) }; [Probe.Keys]::Press(90, 0); foreach ($k in 18, 16, 17) { [Probe.Keys]::Hold($k, $false) } }
function Lock-Clip { [ProbeLock]::Clip() -join ',' }
function Lock-Told([string]$event) { (State).taps | Where-Object event -eq $event | Select-Object -Last 1 }
function Lock-Middle([int[]]$all) { $s = @($all | Sort-Object); $s[[int][Math]::Floor($s.Count / 2)] }
# Whether what the desktop was told is the pixel the pointer is on: 0 the picture's first, 1 its last.
function Lock-Fits($told, [int[]]$at, [int[]]$picture) {
  $w = $picture[2] - $picture[0] - 1; $h = $picture[3] - $picture[1] - 1
  $told -and $null -ne $told.x -and [Math]::Abs($told.x * $w - ($at[0] - $picture[0])) -lt 0.001 -and [Math]::Abs($told.y * $h - ($at[1] - $picture[1])) -lt 0.001
}
function Lock-Free {
  $h = @((State).pointer.holds); if ($h.Count -and $h[-1].on) { & $lockKeys; $null = Wait-For 'the lock of the step before off' 5 { -not @((State).pointer.holds)[-1].on } }; Lock-Clip
}
function Lock-On([string]$free) {
  $count = @((State).pointer.holds).Count; & $lockKeys; $null = Wait-For 'the lock at the desktop' 5 { $h = @((State).pointer.holds); $h.Count -gt $count -and $h[-1].on }
  $null = Wait-For 'the pointer held in the picture' 3 { (Lock-Clip) -ne $free }; , [ProbeLock]::Clip()
}
# The cursor: this PC's own, in the desktop's shape, from the first moment of the lock on and as long as it stays.
App-Step 'mouseLock' {
  $v = [ordered]@{}; $free = Lock-Free; $p = Wait-For 'the picture' 5 { Picture }; Click ([int]($p.x + $p.width * 0.6)) ([int]($p.y + $p.height * 0.4)); $v.unmoved = [ProbeLock]::Said()
  # Windows shows no cursor until a mouse has moved (flags 2); until here the pointer was only put to places.
  [ProbeLock]::Push(2, 1); Start-Sleep -Milliseconds 700; $v.before = [ProbeLock]::Said(); if (-not [ProbeLock]::Shown()) { throw "no cursor before the lock: $($v | ConvertTo-Json -Compress)" }
  $picture = Lock-On $free; $watch = [Diagnostics.Stopwatch]::StartNew(); $v.first = [ProbeLock]::Said(); $away = 0; $last = ''
  while ($watch.ElapsedMilliseconds -lt 1500) { $said = [ProbeLock]::Said(); if ($said -ne $last) { $v["ms$($watch.ElapsedMilliseconds)"] = $said; $last = $said }; if (-not [ProbeLock]::Shown()) { $away++ }; Start-Sleep -Milliseconds 5 }
  [ProbeLock]::Push(3, 2); Start-Sleep -Milliseconds 100; $v.moved = [ProbeLock]::Said(); $source = (State).source; $v.picture = $picture -join ','; $v.source = $source -join 'x'; Save-Screen 'lock-places'
  if (($picture[2] - $picture[0]) -ne $source[0] -or ($picture[3] - $picture[1]) -ne $source[1]) { throw "the pointer is held in $($picture -join ','), the picture is $($source -join 'x')" }
  if ($away -or -not [ProbeLock]::Shown()) { throw "no cursor under the lock, $away times: $($v | ConvertTo-Json -Compress)" }; if ([ProbeLock]::Shape() -ne '24x24') { throw "not the desktop's cursor: $($v | ConvertTo-Json -Compress)" }
  $v
}
App-Step 'mouseLockPlaces' {
  $v = [ordered]@{}; $chance = New-Object Random 7; $free = Lock-Free; $picture = Lock-On $free; $source = (State).source
  # Places all over the picture, the four corners among them, and what a hand draws.
  $late = New-Object System.Collections.Generic.List[int]; $w = $source[0]; $h = $source[1]
  $places = @(@(0, 0), @(($w - 1), 0), @(0, ($h - 1)), @(($w - 1), ($h - 1))) + @(1..36 | ForEach-Object { , @($chance.Next($w), $chance.Next($h)) })
  foreach ($to in $places) {
    $x = $picture[0] + $to[0]; $y = $picture[1] + $to[1]; $from = [DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds(); [void][Probe.Mouse]::SetCursorPos($x, $y)
    $told = Wait-For "the place $($to -join ',')" 2 { $m = Lock-Told 'move'; if (Lock-Fits $m @($x, $y) $picture) { $m } }; $late.Add([int]($told.at - $from))
  }
  $v.places = $places.Count; $v.lateMs = [ordered]@{ middle = Lock-Middle $late; most = ($late | Measure-Object -Maximum).Maximum }
  foreach ($round in 1..6) { [void][Probe.Mouse]::SetCursorPos($picture[0] + [int]($w / 2), $picture[1] + [int]($h / 2)); $null = [ProbeLock]::Stroke(120, 9); Start-Sleep -Milliseconds 150; $at = [ProbeLock]::At(); if (-not (Lock-Fits (Lock-Told 'move') $at $picture)) { throw "after a stroke the pointer is at $($at -join ','), the desktop was told $(Lock-Told 'move' | ConvertTo-Json -Compress)" } }
  # A click goes down where the pointer is seen, also when the hand has only just stopped.
  foreach ($round in 1..12) {
    $null = [ProbeLock]::Stroke(20, 14); $at = [ProbeLock]::At(); [ProbeLock]::Left($true); Start-Sleep -Milliseconds 40; [ProbeLock]::Left($false); Start-Sleep -Milliseconds 120
    $down = @((State).taps | Where-Object event -eq 'button' | Select-Object -Last 2); if ($down.Count -ne 2 -or -not $down[0].down -or $down[1].down -or -not (Lock-Fits $down[0] $at $picture)) { throw "a click at $($at -join ','): $($down | ConvertTo-Json -Compress)" }
  }
  # It cannot leave: pushed far out it stands on the last pixel, which is where games scroll.
  [ProbeLock]::Push(-9000, -9000); Start-Sleep -Milliseconds 150; $corner = [ProbeLock]::At(); $m = Lock-Told 'move'; if (($corner -join ',') -ne "$($picture[0]),$($picture[1])" -or $m.x -ne 0 -or $m.y -ne 0) { throw "the first corner: $($corner -join ',') $($m | ConvertTo-Json -Compress)" }
  [ProbeLock]::Push(9000, 9000); Start-Sleep -Milliseconds 150; $corner = [ProbeLock]::At(); $m = Lock-Told 'move'; if (($corner -join ',') -ne "$($picture[2] - 1),$($picture[3] - 1)" -or $m.x -ne 1 -or $m.y -ne 1) { throw "the last corner: $($corner -join ',') $($m | ConvertTo-Json -Compress)" }
  $v
}
App-Step 'mouseLockGame' {
  $v = [ordered]@{}; $free = Lock-Free; $picture = Lock-On $free; $w = $picture[2] - $picture[0]; $h = $picture[3] - $picture[1]; Start-Sleep -Milliseconds 300
  # A game hides the cursor: from then on movement goes, count for count, and no place.
  $wheel = (State).wheel.y; $from = Get-Date; Act game; $null = Wait-For 'the cursor hidden here too' 3 { -not [ProbeLock]::Shown() }; $v.gameMs = [int]((Get-Date) - $from).TotalMilliseconds; Start-Sleep -Milliseconds 300
  $before = State; $sum = @(0, 0); foreach ($round in 1..5) { $s = [ProbeLock]::Stroke(100, 11); $sum[0] += $s[0]; $sum[1] += $s[1]; [ProbeLock]::Push(37, -21); $sum[0] += 37; $sum[1] -= 21 }; Start-Sleep -Milliseconds 200
  $now = State; $moved = @(($now.pointer.relative.x - $before.pointer.relative.x), ($now.pointer.relative.y - $before.pointer.relative.y)); $v.game = [ordered]@{ pushed = $sum -join ','; arrived = $moved -join ','; messages = $now.pointer.relative.count - $before.pointer.relative.count }
  if (($moved -join ',') -ne ($sum -join ',')) { throw "in the game: pushed $($sum -join ','), arrived $($moved -join ',')" }; if ([int]$now.inputs.move -ne [int]$before.inputs.move) { throw 'a place went out while the game has the mouse' }
  if (-not @($now.pointer.composes)[-1].on) { throw 'the desktop was not asked to draw its cursor' }
  [ProbeLock]::Left($true); Start-Sleep -Milliseconds 40; [ProbeLock]::Left($false); [ProbeLock]::Wheel(120); Start-Sleep -Milliseconds 200; $down = @((State).taps | Where-Object event -eq 'button' | Select-Object -Last 2)
  if (-not $down[0].down -or $down[1].down -or $null -ne $down[0].x -or $null -ne $down[1].x) { throw "a click in the game: $($down | ConvertTo-Json -Compress)" }; if ((State).wheel.y -ne $wheel + 120) { throw "a wheel turn in the game: $((State).wheel.y - $wheel)" }
  # The game shows its cursor again: the pointer goes on from there, in the whole picture.
  $from = Get-Date; Act desktop; $null = Wait-For 'the cursor back' 3 { [ProbeLock]::Shown() -and (Lock-Clip) -eq ($picture -join ',') }; $v.backMs = [int]((Get-Date) - $from).TotalMilliseconds; $at = [ProbeLock]::At()
  $want = @(($picture[0] + [Math]::Round(0.25 * ($w - 1))), ($picture[1] + [Math]::Round(0.75 * ($h - 1)))); if ([Math]::Abs($at[0] - $want[0]) -gt 1 -or [Math]::Abs($at[1] - $want[1]) -gt 1) { throw "back at $($at -join ','), not at $($want -join ',')" }
  $null = [ProbeLock]::Stroke(40, 6); Start-Sleep -Milliseconds 150; if (-not (Lock-Fits (Lock-Told 'move') ([ProbeLock]::At()) $picture)) { throw 'after the game the places do not fit' }; if (@((State).pointer.composes)[-1].on) { throw 'the desktop still draws its cursor' }
  # The keys again: free, and the pointer stays where it is.
  $at = [ProbeLock]::At() -join ','; & $lockKeys; $null = Wait-For 'the pointer free' 3 { (Lock-Clip) -eq $free }; $null = Wait-For 'the desktop told so' 3 { -not @((State).pointer.holds)[-1].on }; if (([ProbeLock]::At() -join ',') -ne $at) { throw "the pointer went from $at to $([ProbeLock]::At() -join ',')" }
  $v
}
App-Step 'mouseLockEnds' {
  $v = [ordered]@{}; $free = Lock-Free; $window = Session-Window; $main = foreach ($id in App-Ids) { foreach ($w in [ProbeView]::Windows($id)) { if ($w.Value -eq 'Multitap') { $w.Key } } }
  # Another window in front ends it; a click into the picture takes the mouse again, and is a click at the desktop too.
  # (Alt+Tab belongs to the desktop: the other window comes as by its button in the taskbar.)
  [void][ProbeView]::ShowWindow($main, 7); Start-Sleep -Milliseconds 700; $picture = Lock-On $free; [void][ProbeView]::PostMessage($main, 0x112, [IntPtr]0xF120, [IntPtr]::Zero)
  $null = Wait-For 'the pointer free in another window' 5 { [ProbeView]::GetForegroundWindow() -ne $window -and (Lock-Clip) -eq $free }; $null = Wait-For 'the desktop told so' 3 { -not @((State).pointer.holds)[-1].on }; $v.otherWindow = 'free'
  [void][ProbeView]::ShowWindow($window, 6); Start-Sleep 1; [void][ProbeView]::ShowWindow($window, 9); $p = Moving 'back' 10; $holds = @((State).pointer.holds).Count; $x = [int]($p.x + $p.width * 0.7); $y = [int]($p.y + $p.height * 0.7); Click $x $y
  $null = Wait-For 'the mouse taken by a click' 5 { $h = @((State).pointer.holds); $h.Count -gt $holds -and $h[-1].on -and (Lock-Clip) -ne $free }; $picture = [ProbeLock]::Clip(); Start-Sleep -Milliseconds 200
  $down = @((State).taps | Where-Object event -eq 'button' | Select-Object -Last 2); if (-not $down[0].down -or -not (Lock-Fits $down[0] @($x, $y) $picture)) { throw "that click at the desktop: $($down | ConvertTo-Json -Compress), at $x,$y in $($picture -join ',')" }; $v.click = 'taken'
  # The connection is cut: the same session goes on, and its desktop is told again.
  $before = State; $holds = @($before.pointer.holds).Count; Act cut; $null = Wait-For 'the lock told again' 15 { $h = @((State).pointer.holds); $h.Count -gt $holds -and $h[-1].on }; if ((State).starts -ne $before.starts) { throw 'a new session instead of the same one' }
  $null = Moving 'after the cut' 10; if ((Lock-Clip) -ne ($picture -join ',')) { throw "after the cut the pointer is held in $(Lock-Clip)" }; $null = [ProbeLock]::Stroke(40, 6); Start-Sleep -Milliseconds 200; if (-not (Lock-Fits (Lock-Told 'move') ([ProbeLock]::At()) $picture)) { throw 'after the cut the places do not fit' }; $v.cut = 'told again'
  # Made small it is free, and nothing is left held.
  [void][ProbeView]::ShowWindow($window, 6); $null = Wait-For 'the pointer free of a small window' 5 { (Lock-Clip) -eq $free }; [void][ProbeView]::ShowWindow($window, 9); $null = Moving 'back again' 10; if ((Lock-Clip) -ne $free) { throw 'held again without a click' }
  # The keys switch it off for good: a click takes nothing any more. (A window that was small has the keyboard, and with it the keys, from the first click on; that click takes the mouse too.)
  $p = Wait-For 'the picture' 5 { Picture }; Click ([int]($p.x + $p.width * 0.6)) ([int]($p.y + $p.height * 0.6)); $null = Wait-For 'the mouse taken again' 5 { @((State).pointer.holds)[-1].on -and (Lock-Clip) -ne $free }
  & $lockKeys; $null = Wait-For 'the lock off' 5 { -not @((State).pointer.holds)[-1].on -and (Lock-Clip) -eq $free }; Click ([int]($p.x + $p.width * 0.4)) ([int]($p.y + $p.height * 0.4)); Start-Sleep 1
  if ((Lock-Clip) -ne $free -or @((State).pointer.holds)[-1].on) { throw 'a click takes the mouse with the lock off' }; $v.off = 'off'; $v
}
