# The Windows app on a Windows that never had it (a machine made for this, thrown away afterwards), used as a person
# uses it: the installer, the server address, the sign-in, a desktop, its window in other sizes, a connection that is
# cut, an app that is killed, and the removal. It looks at what is really on the screen.
#   $env:MULTITAP_THROWAWAY_MACHINE = 'yes'; run.ps1 -Installer <Multitap-x.y.z.exe> -Out <folder> [-From <an earlier Multitap-x.y.z.exe>] [-Person <account name>] [-ClockAhead <hours>] [-Behind <rest|list|pointer|play|others|second|full|screen>] [-Monitoring]
# -Person: an ordinary account of that name uses the app, and another administrator account installs and removes it.
# -ClockAhead: the app's PC has a clock that many hours ahead of the server's (the server's is put behind).
# -Behind: after the first connection only this, whether the main window stays behind the desktop's (behind.ps1), and none of the rest.
# -Monitoring: the account is an administrator; after the first connection only the monitoring in the app (monitoring.ps1), and none of the rest.
# The server is this repository's code with a stand-in Host that streams a test picture (tools/android-device-qa/host.mjs).
# Writes <Out>\result.json (one row for each step) and a picture of the screen after each; nothing is tried again to pass.
param([Parameter(Mandatory)][string]$Installer, [Parameter(Mandatory)][string]$Out, [string]$From = '', [string]$Person = '', [int]$ClockAhead = 0, [ValidateSet('', 'rest', 'list', 'pointer', 'play', 'others', 'second', 'full', 'screen')][string]$Behind = '', [switch]$Monitoring)
$ErrorActionPreference = 'Stop'
# GitHub starts this below normal priority, and what it starts inherits that: not what a person gets.
(Get-Process -Id $PID).PriorityClass = 'Normal'
if ($env:MULTITAP_THROWAWAY_MACHINE -ne 'yes') { throw 'Set MULTITAP_THROWAWAY_MACHINE=yes on a machine made for this.' }
$here = $PSScriptRoot; New-Item -ItemType Directory -Force $Out | Out-Null; $Out = (Resolve-Path $Out).Path; $Installer = (Resolve-Path $Installer).Path; if ($From) { $From = (Resolve-Path $From).Path }
$origin = 'http://127.0.0.1:8080'; $control = 'http://127.0.0.1:8081'
. (Join-Path $here '..\windows-desktop-qa\steps.ps1')
. (Join-Path $here 'app.ps1')
. (Join-Path $here 'starts.ps1')

if ($Person) {
  $ordinary = New-Account $Person 'S-1-5-32-545'; $approver = New-Account 'approver' 'S-1-5-32-544'
  # Signed in all the time, as at a real PC: without a program of theirs Windows would unload the account's registry.
  $null = Start-Process powershell -Credential $ordinary -LoadUserProfile -WorkingDirectory 'C:\' -WindowStyle Hidden -ArgumentList '-NoProfile', '-Command', 'Start-Sleep 3600'
}
$room = [ProbeView]::LargestScreen(); Start-Sleep 2
$os = Get-CimInstance Win32_OperatingSystem
$windows = [ordered]@{ name = $os.Caption; build = $os.Version; display = @(Get-CimInstance Win32_VideoController | ForEach-Object { "$($_.Name) $($_.CurrentHorizontalResolution)x$($_.CurrentVerticalResolution)" }); screen = $room }
$windows | ConvertTo-Json -Depth 4 | Write-Host

function State { Invoke-RestMethod "$control/state" }
function Act([string]$name) { $null = Invoke-RestMethod -Method Post "$control/do/$name" }
function Picture { $w = Session-Window; if (-not $w) { return }; $p = [ProbeView]::Picture($w); if ($p) { [pscustomobject]@{ x = $p[0]; y = $p[1]; width = $p[2]; height = $p[3]; square = $p[4] } } }
# A picture that is there and moves. -Still: how many seconds it may stay as it was before the interruption.
function Moving([string]$what, [int]$seconds, [scriptblock]$fits = { $true }, [int]$still = 8) {
  $at = Get-Date; $first = Wait-For "$what`: the picture" $seconds { $p = Picture; if ($p -and (& $fits $p)) { $p } }; $seen = [int]((Get-Date) - $at).TotalMilliseconds
  $next = Wait-For "$what`: the picture moves" $still { $p = Picture; if ($p -and $p.square -ge 0 -and $p.square -ne $first.square) { $p } }
  [ordered]@{ ms = $seen; movedMs = [int]((Get-Date) - $at).TotalMilliseconds; x = $next.x; y = $next.y; width = $next.width; height = $next.height }
}

# -Button: the words on the card's button (a desktop left in full screen says so there).
function Connect([string]$Button = '^Stream$') {
  $before = State; $null = Click-Words $apps $Button 30; $null = Wait-For 'the question' 15 { Find-Words $apps '^Connect to Probe desktop' }
  $null = Click-Words $apps '^Connect$' 10; $at = Get-Date
  $null = Wait-For 'session.start at the Host' 20 { (State).starts -gt $before.starts }; $started = [int]((Get-Date) - $at).TotalMilliseconds
  $p = Moving 'connect' 20; $s = State
  # The note about the toolbar, once for a new user. The desktop's window tells a screen reader no words: its button is found by its colour.
  $note = [ProbeView]::Amber((Session-Window)); if ($note) { Click $note[0] $note[1]; Start-Sleep 1 }
  [ordered]@{ startMs = $started; picture = $p; source = $s.source; encoded = $s.encoded; note = [bool]$note }
}

$env:MAKE_CLIP = Join-Path $env:ProgramFiles 'Git\bin\bash.exe'; $clips = Join-Path $Out 'clips'; New-Item -ItemType Directory -Force $clips | Out-Null; $env:SERVER_CLOCK_BEHIND = $ClockAhead; $env:PROBE_POINTER = 'yes'; if ($Monitoring) { $env:PROBE_ROLE = 'admin' }
$broker = Start-Process node -ArgumentList '--import', ([Uri]"$(Resolve-Path (Join-Path $here '..\android-device-qa\clock.mjs'))").AbsoluteUri, "`"$(Resolve-Path (Join-Path $here '..\android-device-qa\host.mjs'))`"", "`"$clips`"", $origin, '8080', '8081', '8082' -RedirectStandardOutput (Join-Path $Out 'server.log') -RedirectStandardError (Join-Path $Out 'server-errors.log') -PassThru -WindowStyle Hidden
$broker.PriorityClass = 'High'
$load = Start-Process powershell -ArgumentList '-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', "`"$(Join-Path $here 'load.ps1')`"", '-Out', "`"$Out`"" -WindowStyle Hidden -PassThru
try {
  App-Step 'server' { (Wait-For 'the server' 30 { State }).version } -Needed
  App-Step 'install' {
    if (-not $From) { return Run-Setup $Installer }
    # Setups before 1.1.76 cannot install from a user folder with a long name, which GitHub's has: theirs is C:\t. The update runs from the real one.
    $own = $env:TEMP; if ([version][regex]::Match((Split-Path $From -Leaf), '\d+\.\d+\.\d+').Value -lt [version]'1.1.76') { New-Item -ItemType Directory -Force C:\t | Out-Null; $env:TEMP = $env:TMP = 'C:\t' }
    try { Run-Setup $From } finally { $env:TEMP = $env:TMP = $own }
  } -Needed
  if (-not $Person) { App-Step 'firstScreen' { $null = Wait-For 'the app opened by the setup' 20 { App-Ids }; $null = Wait-For 'its first screen' 40 { Find-Words $apps 'Server setup needed' }; Measure-Starts } }
  First-Use
  # app-monitoring-v1: the list of a person has no Monitoring. An administrator's has it (monitoring.ps1).
  if (-not $Monitoring) { App-Step 'noMonitoring' { Start-Sleep 2; if (Find-Words $apps '^Monitoring$') { throw 'the list of a person offers Monitoring' }; 'not offered' } }
  App-Step 'connect' { Connect } -Needed
  if ($Monitoring) { . (Join-Path $here 'monitoring.ps1'); if (-not $stopped) { $script:stopped = 'not asked for' } }
  if ($Behind) { . (Join-Path $here 'behind.ps1'); if (-not $stopped) { $script:stopped = 'not asked for' } }
  App-Step 'click' {
    $p = Wait-For 'the picture' 5 { Picture }; $before = State; Click ([int]($p.x + $p.width * 3 / 4)) ([int]($p.y + $p.height / 4))
    $null = Wait-For 'a click at the Host' 5 { (State).inputs.button -gt [int]$before.inputs.button }; (State).taps | Where-Object event -eq button | Select-Object -Last 2
  }
  App-Step 'key' { $before = State; [Probe.Keys]::Press(75, 0); $null = Wait-For 'a key at the Host' 5 { $i = (State).inputs; ([int]$i.key + [int]$i.text) -gt ([int]$before.inputs.key + [int]$before.inputs.text) }; (State).text | Select-Object -Last 2 }
  # The desktop's window is open and connected: connecting to it from the list brings that window forward with the keyboard. Nothing is
  # asked, and nothing new begins at the Host.
  if ([version]((Get-Item $app).VersionInfo.ProductVersion -replace '\+.*') -ge [version]'1.1.104') { App-Step 'cardAgain' {
    $window = Session-Window; $before = State; [void][ProbeView]::ShowWindow($window, 6); Start-Sleep 2; $null = Click-Words $apps '^Stream$' 10; $at = Get-Date
    $null = Wait-For 'the window of the desktop in front' 10 { [ProbeView]::GetForegroundWindow() -eq $window }; $ms = [int]((Get-Date) - $at).TotalMilliseconds; $p = Moving 'the open desktop' 10
    if (Find-Words $apps '^Connect to Probe desktop') { throw 'the app asked about a desktop that is open' }; if ((State).starts -ne $before.starts) { throw 'a new session instead of the same one' }
    [Probe.Keys]::Press(75, 0); $null = Wait-For 'a key at the Host' 5 { $i = (State).inputs; ([int]$i.key + [int]$i.text) -gt ([int]$before.inputs.key + [int]$before.inputs.text) }; [ordered]@{ frontMs = $ms; picture = $p }
  } }
  # The keyboard goes along with a desktop's window that is called to the front, minimised or only covered: by its card in the list,
  # by the shortcut from the list, and by Windows' taskbar. K is pressed again and again from the moment the window is in front, and
  # one of them has to arrive. In 6 of 36 tries with the card none did (2026-12-27, before 1.1.104 was out). FRONT_ROUNDS: how often each way.
  if ([version]((Get-Item $app).VersionInfo.ProductVersion -replace '\+.*') -ge [version]'1.1.104') { App-Step 'frontKeys' {
    $window = Session-Window; $main = foreach ($id in App-Ids) { foreach ($w in [ProbeView]::Windows($id)) { if ($w.Value -eq 'Multitap') { $w.Key } } }
    $list = { $f = [ProbeView]::Frame($main) -split '[, x]'; Click ([int]$f[0] + 500) ([int]$f[1] + 14); Start-Sleep -Milliseconds 700 }
    $rounds = if ($env:FRONT_ROUNDS) { [int]$env:FRONT_ROUNDS } else { 3 }; $all = [ordered]@{}; $bad = @()
    foreach ($way in 'card', 'covered', 'shortcut', 'taskbar') { $all[$way] = @(foreach ($round in 1..$rounds) {
      if ($way -eq 'covered') { & $list } else { [void][ProbeView]::ShowWindow($window, 6) }
      Start-Sleep -Milliseconds 1200; if ([ProbeView]::GetForegroundWindow() -ne $main) { & $list }
      $before = (State).inputs; $count = [int]$before.key + [int]$before.text
      switch ($way) {
        # Real keys, with their scan codes: without them Flutter takes Ctrl and Alt for held after this, and a dialog ignores Enter.
        'shortcut' { foreach ($k in 17, 18, 16, 9) { [Probe.Keys]::Hold($k, $true) }; foreach ($k in 9, 16, 18, 17) { [Probe.Keys]::Hold($k, $false) } }
        'taskbar' { [void][ProbeView]::PostMessage($window, 0x112, [IntPtr]0xF120, [IntPtr]::Zero) }
        default { $null = Click-Words $apps '^Stream$' 10 }
      }
      $watch = [Diagnostics.Stopwatch]::StartNew(); while ([ProbeView]::GetForegroundWindow() -ne $window -and $watch.ElapsedMilliseconds -lt 5000) { Start-Sleep -Milliseconds 2 }
      if ([ProbeView]::GetForegroundWindow() -ne $window) { $bad += "$way ${round}: not in front within 5 s"; Save-Screen "behind-$way-$round"; & $list; continue }
      $watch.Restart(); $ms = -1
      while ($ms -lt 0 -and $watch.ElapsedMilliseconds -lt 6000) {
        $now = [int]$watch.ElapsedMilliseconds; [Probe.Keys]::Press(75, 0); Start-Sleep -Milliseconds 25; $i = (State).inputs; if (([int]$i.key + [int]$i.text) -gt $count) { $ms = $now }
      }
      if ($ms -lt 0) { $bad += "$way ${round}: no key within 6 s"; Save-Screen "lost-$way-$round"; $p = Wait-For 'the picture' 5 { Picture }; Click ([int]($p.x + $p.width * 3 / 4)) ([int]($p.y + $p.height / 4)); Start-Sleep 1 }
      $ms
    }) }
    if ($bad) { throw "$($bad -join '; ') $($all | ConvertTo-Json -Compress)" }; $all
  } }
  App-Step 'udp' { $at = Get-Date; $null = Wait-For 'video on UDP' 15 { $s = State; $s.path -eq 'udp' -and $s.udp.feedbacks -gt 5 }; [ordered]@{ ms = [int]((Get-Date) - $at).TotalMilliseconds; picture = Moving 'on UDP' 5; udp = (State).udp } }
  # The mouse lock, on a desktop with a mouse of its own (lock.ps1).
  if ([version]((Get-Item $app).VersionInfo.ProductVersion -replace '\+.*') -ge [version]'1.1.107' -or (State).pointer.negotiated) { . (Join-Path $here 'lock.ps1') }
  App-Step 'sizes' {
    $window = Session-Window; if (-not $window) { throw 'no window of the desktop' }; $room = [Windows.Forms.Screen]::PrimaryScreen.WorkingArea
    foreach ($part in 0.6, 0.85, 0.7) {
      $before = State; $w = [int]($room.Width * $part); $h = [int]($room.Height * $part); $at = Get-Date; [void][ProbeView]::SetWindowPos($window, [IntPtr]::Zero, $room.X + 10, $room.Y + 10, $w, $h, 0x14)
      # The desktop takes the window's new size: a new picture that fills the window from side to side.
      $null = Wait-For "a size asked for $w x $h" 10 { $s = State; $s.source -and "$($s.source)" -ne "$($before.source)" }; $asked = [int]((Get-Date) - $at).TotalMilliseconds
      $p = Moving "$w x $h" 10 { param($p) $p.width -gt $w * 0.9 -and $p.width -le $w }
      [ordered]@{ window = "$w x $h"; source = "$((State).source)"; askedMs = $asked; picture = $p }
    }
  }
  App-Step 'minimised' {
    $window = Session-Window; $before = State; [void][ProbeView]::ShowWindow($window, 6); Start-Sleep 10; if (Picture) { throw 'the picture is still on the screen' }
    $at = Get-Date; [void][ProbeView]::ShowWindow($window, 9); $p = Moving 'back' 10; if ((State).starts -ne $before.starts) { throw 'a new session instead of the same one' }; $p
  }
  # The session goes on after both: no second session.start at the Host.
  App-Step 'cut' { $before = State; Act cut; Start-Sleep -Milliseconds 300; $p = Moving 'after a cut' 15; if ((State).starts -ne $before.starts) { throw 'a new session instead of the same one' }; $p }
  App-Step 'outage' {
    $before = State; Act refuse; Act cut; Start-Sleep 6; Act accept; $at = Get-Date; $p = Moving 'after 6 s without a server' 25 { $true } 25
    $s = State; if ($s.starts -ne $before.starts) { throw 'a new session instead of the same one' }; $p.backAfterMs = [int]((Get-Date) - $at).TotalMilliseconds; $p
  }
  App-Step 'close' { $before = State; $script:left = [ProbeView]::Frame((Session-Window)); [void][ProbeView]::PostMessage((Session-Window), 0x10, [IntPtr]::Zero, [IntPtr]::Zero); $null = Wait-For 'the question' 15 { Find-Words $apps '^Disconnect\?' }; Start-Sleep 1; Save-Screen 'close-question'; [Probe.Keys]::Press(13, 0); $null = Wait-For 'session.stop at the Host' 10 { (State).stops -gt $before.stops }; $null = Wait-For 'the desktop list' 10 { Find-Words $apps '^Stream$' }; 'the desktop list is back' }
  # From 1.1.79 on the desktop's window opens where it was left, and the stream starts at that size.
  App-Step 'again' {
    $sizes = @((State).resizes).Count; $c = Connect; $c.left = $script:left; $c.place = [ProbeView]::Frame((Session-Window)); $c.sizes = @((State).resizes).Count - $sizes
    if ([version]((Get-Item $app).VersionInfo.ProductVersion -replace '\+.*') -ge [version]'1.1.79' -and ($c.place -ne $c.left -or $c.sizes -ne 1)) { throw "not where it was left: $($c | ConvertTo-Json -Compress -Depth 6)" }; $c
  }
  if ($From) {
    # The update with a desktop open: the app closes, the new one opens by itself.
    App-Step 'update' {
      $done = Run-Setup $Installer; $done.calmAfter = Wait-Calm; $null = Test-Icons; $done
    } -Needed
    App-Step 'afterUpdate' {
      # The setup opens the app for the owner of the Windows desktop, who is not this test's person.
      if ($ordinary) { App-Ids | ForEach-Object { Stop-Process -Id $_ -Force }; Start-Sleep 2 }
      if (-not (App-Ids)) { Start-App }; $null = Wait-For 'the sign-in' 40 { Find-Words $apps '^Sign in$' }; Sign-In
      # An app before 1.1.74 left no note of its own sign-in: the new one asks about it once.
      $asks = [version][regex]::Match((Split-Path $From -Leaf), '\d+\.\d+\.\d+').Value -lt [version]'1.1.74'
      $null = Wait-For 'the desktop list' 30 { Find-Words $apps '^Stream$|^Sign out and sign in$' }; $asked = [bool](Find-Words $apps '^Sign out and sign in$')
      if ($asked) { if (-not $asks) { throw 'asked about the sign-in of its own earlier run' }; $null = Click-Words $apps '^Sign out and sign in$' 5 }
      $c = Connect; $c.asked = $asked; $c }
  }
  # Ended from outside, as Task Manager does: the next run signs in without a question about the sign-in it left, and says so once.
  App-Step 'killed' {
    App-Ids | ForEach-Object { Stop-Process -Id $_ -Force }; Start-Sleep 2; Start-App; $null = Wait-For 'the sign-in' 40 { Find-Words $apps '^Sign in$' }; Sign-In
    $next = Wait-For 'the desktop list' 30 { Find-Words $apps '^Stream$|^Sign out and sign in$' }; if ($next.Current.Name -match '^Sign out') { throw 'asked about the sign-in of its own earlier run' }
    (Wait-For 'the record of the earlier end' 60 { Invoke-RestMethod "$control/events" | ForEach-Object { $_ } | Where-Object { $_.event -eq 'appStarted' -and "$($_.code)$($_ | ConvertTo-Json -Compress -Depth 6)" -match 'app_ended' } | Select-Object -First 1 })
  }
  # The same five times more: how long from the start to the desktop list, and that none stays at the sign-in.
  App-Step 'starts' {
    foreach ($round in 1..5) {
      App-Ids | ForEach-Object { Stop-Process -Id $_ -Force }; Start-Sleep 1; $left = @(App-Ids).Count; $at = Get-Date; Start-App; $null = Wait-For "start $round ($left of the earlier run not gone yet), the sign-in" 40 { Find-Words $apps '^Sign in$' }; $seen = [int]((Get-Date) - $at).TotalMilliseconds
      Sign-In; $at = Get-Date; $next = Wait-For "start $round, the desktop list" 30 { Find-Words $apps '^Stream$|^Sign out and sign in$' }; if ($next.Current.Name -match '^Sign out') { throw "start $round asked about the sign-in of its own earlier run" }
      [ordered]@{ earlierStillThere = $left; signInMs = $seen; listMs = [int]((Get-Date) - $at).TotalMilliseconds }
    }
  }
  # Quit for good (the tray's and the account menu's request, WM_CLOSE) and started again at once: the old app ends its
  # sign-in first, and the new start must not show the window that is about to close and go away with it.
  App-Step 'quit' {
    foreach ($pause in 0, 150, 400) {
      $old = App-Ids; $main = foreach ($id in $old) { foreach ($w in [ProbeView]::Windows($id)) { if ($w.Value -eq 'Multitap') { $w.Key } } }; if (@($main).Count -ne 1) { throw "$(@($main).Count) main windows" }
      $at = Get-Date; [void][ProbeView]::PostMessage($main, 0x10, [IntPtr]::Zero, [IntPtr]::Zero); Start-Sleep -Milliseconds $pause; $there = @(App-Ids | Where-Object { $_ -in $old }).Count; Start-App
      $null = Wait-For "started $pause ms after the quit ($there of the earlier run not gone yet), the sign-in" 40 { if (-not (App-Ids | Where-Object { $_ -in $old })) { Find-Words $apps '^Sign in$' } }; $seen = [int]((Get-Date) - $at).TotalMilliseconds
      Sign-In; $next = Wait-For "after the quit, the desktop list" 30 { Find-Words $apps '^Stream$|^Sign out and sign in$' }; if ($next.Current.Name -match '^Sign out') { throw 'asked about the sign-in of its own earlier run' }
      [ordered]@{ pause = $pause; earlierStillThere = $there; signInMs = $seen }
    }
  }
  # A desktop icon that its user deleted stays away after an update, one that the app makes by itself and one with the installer's window
  # ("/MultitapManual"), and an icon under another name stays the only one. A setup file run by hand makes it again. Every update here is
  # this same version once more. Apps before 1.1.106 make the icon each time.
  if ([version]((Get-Item $app).VersionInfo.ProductVersion -replace '\+.*') -ge [version]'1.1.106') { App-Step 'iconGone' {
    $icon = Test-Icons; $renamed = Join-Path (Split-Path $icon) 'My desktops.lnk'; $menu = Join-Path ([Environment]::GetFolderPath('CommonPrograms')) 'Multitap.lnk'; $staged = Stage-Setup $Installer
    $icons = { @([Environment]::GetFolderPath('Desktop'), [Environment]::GetFolderPath('CommonDesktopDirectory') | ForEach-Object { Get-ChildItem $_ -Filter *.lnk } | Where-Object { (Link-Target $_.FullName) -eq $app } | ForEach-Object Name) -join ', ' }
    $after = { param($what, $want) $null = Wait-For "$what`: the app opened by the setup" 20 { App-Ids }; $now = & $icons; if ($now -ne $want) { throw "$what`: on the desktop: `"$now`", not `"$want`"" }; if ((Link-Target $menu) -ne $app) { throw "$what`: the Start menu opens $(Link-Target $menu)" }; $now }
    $update = { $setup = Start-Approved $staged '/MultitapUpdate'; if (-not $setup.WaitForExit(180000)) { Save-Screen 'icon-gone-update'; throw 'the update did not end within 3 minutes' }; if ($setup.ExitCode -ne 0) { throw "the update ended with exit $($setup.ExitCode)" } }
    $v = [ordered]@{}
    Remove-Item -LiteralPath $icon; & $update; $v.updated = & $after 'an update' ''
    $null = Run-Setup $staged '/MultitapManual' 'icon-gone'; $v.updatedWithWindow = & $after 'an update with the window' ''
    $null = Run-Setup $Installer; $v.byHand = & $after 'a setup run by hand' 'Multitap.lnk'
    Rename-Item -LiteralPath $icon (Split-Path -Leaf $renamed); & $update; $v.renamed = & $after 'an update beside a renamed icon' 'My desktops.lnk'; Rename-Item -LiteralPath $renamed (Split-Path -Leaf $icon)
    # The setups open the app for the owner of the Windows desktop. Signed in again, as the step before left it.
    if ($ordinary) { App-Ids | ForEach-Object { Stop-Process -Id $_ -Force }; Start-Sleep 2; Start-App }
    $v.calmAfter = Wait-Calm; $null = Wait-For 'the sign-in' 40 { Find-Words $apps '^Sign in$' }; Sign-In; $null = Wait-For 'the desktop list' 30 { Find-Words $apps '^Stream$' }
    $v.log = @(Get-Content (Join-Path $env:LOCALAPPDATA 'Multitap\Logs\Installer\install-client.log') -ErrorAction SilentlyContinue | Where-Object { $_ -match 'desktop icon' } | ForEach-Object { $_ -replace '^\S+ ' }); $v
  } }
  App-Step 'afterKill' { Connect }
  # both-devices-v1: the account's phone signs in too (tools/android-device-qa/other-device.mjs). Nothing is asked, and the desktop that is
  # open here goes on. From 1.1.108 on the list says so, and its button signs the phone out.
  App-Step 'phoneToo' {
    $says = '^Also signed in on a phone or tablet'; $before = State; if (Find-Words $apps $says) { throw 'the line is there without a phone' }
    Act phonein; $at = Get-Date; if ((State).other.answer -ne 'signed in') { throw "the phone was not signed in: $((State).other.answer)" }; $v = [ordered]@{}
    if ([version]((Get-Item $app).VersionInfo.ProductVersion -replace '\+.*') -lt [version]'1.1.108') {
      Start-Sleep 3; if (Find-Words $apps $says) { throw 'an app before 1.1.108 says so' }; $v.beside = Moving 'the desktop here' 10; if ((State).starts -ne $before.starts) { throw 'a new session instead of the same one' }; Act otheraway; return $v
    }
    $null = Wait-For 'the line about the phone' 10 { Find-Words $apps $says }; $v.saidMs = [int]((Get-Date) - $at).TotalMilliseconds
    # The desktop goes on beside the phone. Its window lies over the list, so a person puts it aside first: a press there would go to the desktop.
    $v.beside = Moving 'the desktop here' 10; $window = Session-Window; [void][ProbeView]::ShowWindow($window, 6); Start-Sleep 1; Save-Screen 'phone-too'
    $null = Click-Words $apps '^Sign out phone or tablet$' 10; $null = Wait-For 'the question' 10 { Find-Words $apps '^Sign out on the phone or tablet\?' }; Start-Sleep 1; Save-Screen 'phone-question'
    if ((State).other.ended) { throw 'the phone was signed out before the answer' }
    $null = Click-Words $apps '^Sign out phone or tablet$' 10; $null = Wait-For 'the phone hears that it is signed out' 10 { (State).other.ended -eq 'pc_login_replaced' }
    $null = Wait-For 'the line goes' 10 { -not (Find-Words $apps $says) }; $v.told = [bool](Find-Words $apps '^Signed out on the phone or tablet'); Save-Screen 'phone-out'
    [void][ProbeView]::ShowWindow($window, 9); $v.picture = Moving 'the desktop here' 10; if ((State).starts -ne $before.starts) { throw 'a new session instead of the same one' }; $v
  }
  # The other way round: the phone signs this PC out. The desktop's window goes, the app says why and asks for the sign-in, and the phone stays
  # signed in after it. An app before 1.1.108 cannot sign the phone out, so its own sign-in asks and takes the phone's place, as ever.
  App-Step 'signedOutByPhone' {
    $new = [version]((Get-Item $app).VersionInfo.ProductVersion -replace '\+.*') -ge [version]'1.1.108'; $before = State; $v = [ordered]@{}
    Act phonein; if ((State).other.answer -ne 'signed in') { throw "the phone was not signed in: $((State).other.answer)" }
    $at = Get-Date; Act otherout; if ((State).other.signedOut -ne 1) { throw "the phone signed out $((State).other.signedOut)" }
    $null = Wait-For 'the app says why' 15 { Find-Words $apps '^You were signed out from another device|^You signed in somewhere else' }; $v.saidMs = [int]((Get-Date) - $at).TotalMilliseconds; Start-Sleep 1; Save-Screen 'signed-out-by-phone'
    $null = Wait-For 'the window of the desktop goes' 10 { -not (Session-Window) }; $null = Wait-For 'session.stop at the Host' 10 { (State).stops -gt $before.stops }
    $null = Click-Words $apps '^OK$' 15; $null = Wait-For 'the sign-in' 20 { Find-Words $apps '^Sign in$' }; Sign-In
    $next = Wait-For 'the desktop list' 30 { Find-Words $apps '^Stream$|^Sign out and sign in$' }; $v.asked = $next.Current.Name -match '^Sign out'
    if ($v.asked -eq $new) { throw $(if ($new) { 'asked about the phone, which stays signed in' } else { 'an app before 1.1.108 came in beside the phone' }) }
    if ($v.asked) { $null = Click-Words $apps '^Sign out and sign in$' 5; $null = Wait-For 'the desktop list' 30 { Find-Words $apps '^Stream$' }; if ((State).other.ended -ne 'pc_login_replaced') { throw 'the phone is still signed in' } }
    else { $null = Wait-For 'the line about the phone' 10 { Find-Words $apps '^Also signed in on a phone or tablet' }; if ((State).other.ended) { throw 'the phone is signed out' }; Act otheraway; $null = Wait-For 'the line goes' 10 { -not (Find-Words $apps '^Also signed in on') } }
    $v.again = Connect; $v
  }
  # From 1.1.87 on a desktop opens the way its window was left: in full screen after full screen, with the stream started
  # at that size (one size asked for, not the window's and then the screen's), and in a window again after its user went
  # back to one. Maximize is full screen for a desktop's window; Ctrl+Alt+Shift+F12 leaves it.
  App-Step 'fullScreen' {
    if ([version]((Get-Item $app).VersionInfo.ProductVersion -replace '\+.*') -lt [version]'1.1.87') { return 'an app before 1.1.87' }
    $window = Session-Window; if (-not $window) { throw 'no window of the desktop' }; $placed = [ProbeView]::Frame($window); $across = [Windows.Forms.Screen]::FromHandle($window).Bounds.Width
    $wide = { param($p) $p.width -gt $across * 0.9 }
    $shut = { $was = State; [void][ProbeView]::PostMessage((Session-Window), 0x10, [IntPtr]::Zero, [IntPtr]::Zero); $null = Wait-For 'the question' 15 { Find-Words $apps '^Disconnect\?' }; Start-Sleep 1; [Probe.Keys]::Press(13, 0); $null = Wait-For 'session.stop at the Host' 10 { (State).stops -gt $was.stops } }
    $before = State; [void][ProbeView]::ShowWindow($window, 3); $null = Wait-For 'the whole screen' 10 { [ProbeView]::FullScreen((Session-Window)) }
    $entered = Moving 'full screen' 15 $wide; if ((State).starts -ne $before.starts) { throw 'a new session instead of the same one' }
    & $shut; $null = Wait-For 'a card that opens in full screen' 10 { Find-Words $apps '^Streaming . full screen$' }; Save-Screen 'full-screen-card'
    $sizes = @((State).resizes).Count; $full = Connect '^Streaming . full screen$'; $full.sizes = @((State).resizes).Count - $sizes; $full.covers = [ProbeView]::FullScreen((Session-Window)); $full.across = $across
    if (-not $full.covers -or $full.sizes -ne 1 -or -not (& $wide $full.picture)) { throw "not in full screen from the start: $($full | ConvertTo-Json -Compress -Depth 6)" }
    [Probe.Keys]::Chord(123, @(17, 18, 16)); $null = Wait-For 'a window again' 10 { -not [ProbeView]::FullScreen((Session-Window)) }; Start-Sleep 1; $back = [ProbeView]::Frame((Session-Window))
    if ($back -ne $placed) { throw "back at $back, not at $placed" }
    & $shut; $null = Wait-For 'a card that opens in a window' 10 { Find-Words $apps '^Stream$' }
    $sizes = @((State).resizes).Count; $plain = Connect; $plain.sizes = @((State).resizes).Count - $sizes; $plain.place = [ProbeView]::Frame((Session-Window))
    if ([ProbeView]::FullScreen((Session-Window)) -or $plain.place -ne $placed -or $plain.sizes -ne 1) { throw "not a window where it was left ($placed): $($plain | ConvertTo-Json -Compress -Depth 6)" }
    [ordered]@{ entered = $entered; fullScreen = $full; window = $plain }
  }
  # What "Uninstall" in Windows settings runs.
  App-Step 'remove' {
    $entry = Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\MultitapClient'; if ($entry.UninstallString -notmatch '^"([^"]+)"\s*(.*)$') { throw $entry.UninstallString }
    $at = Get-Date; $p = Start-Approved $Matches[1] $Matches[2]
    $ids = { @(Get-CimInstance Win32_Process | Where-Object { $_.CommandLine -match '--uninstall' } | ForEach-Object { [int]$_.ProcessId }) + $p.Id }
    $null = Click-Words $ids '^Remove$' 30 -Button; $null = Wait-For 'the end of the removal' 90 { $b = Find-Words $ids '^Close$' -Button; if ($b -and $b.Current.IsEnabled) { $b } }; Save-Screen 'removed'; $null = Click-Words $ids '^Close$' 10 -Button; Start-Sleep 3
    $left = [ordered]@{}; $files = @(Get-ChildItem (Join-Path $env:ProgramFiles 'Multitap') -Recurse -File -ErrorAction SilentlyContinue); if ($files) { $left.files = @($files | Select-Object -First 5 -ExpandProperty FullName) }
    if (App-Ids) { $left.running = @(App-Ids).Count }; if (Test-Path 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\MultitapClient') { $left.entry = $true }
    $links = @([Environment]::GetFolderPath('Desktop'), [Environment]::GetFolderPath('CommonDesktopDirectory'), [Environment]::GetFolderPath('CommonPrograms'), [Environment]::GetFolderPath('Programs') | ForEach-Object { Get-ChildItem $_ -Recurse -Filter 'Multitap*.lnk' -ErrorAction SilentlyContinue }); if ($links) { $left.links = @($links.FullName) }
    if ($left.Count) { throw ($left | ConvertTo-Json -Compress) }; [ordered]@{ seconds = [int]((Get-Date) - $at).TotalSeconds }
  }
} finally {
  if (-not $load.HasExited) { $load.Kill() }
  try { State | ConvertTo-Json -Depth 8 | Set-Content (Join-Path $Out 'state-end.json') -Encoding UTF8; [Text.Encoding]::UTF8.GetString((Invoke-WebRequest "$control/events" -UseBasicParsing).RawContentStream.ToArray()) | Set-Content (Join-Path $Out 'events.json') -Encoding UTF8 } catch { }
  [ordered]@{ windows = $windows; steps = $steps } | ConvertTo-Json -Depth 10 | Set-Content -LiteralPath (Join-Path $Out 'result.json') -Encoding UTF8
  if (-not $broker.HasExited) { Stop-Process -Id $broker.Id -Force }; Remove-Item -Recurse -Force $clips -ErrorAction SilentlyContinue
  $logs = Join-Path (App-Data) 'Logs'; if (Test-Path $logs) { Copy-Item -Recurse $logs (Join-Path $Out 'logs') }
  Get-WinEvent -FilterHashtable @{ LogName = 'System', 'Application'; Level = 1, 2; StartTime = $began } -ErrorAction SilentlyContinue | Select-Object TimeCreated, ProviderName, Id, Message | ConvertTo-Json -Depth 3 | Set-Content (Join-Path $Out 'windows-errors.json') -Encoding UTF8
}
exit [int]([bool]($failed -or ($stopped -and $stopped -ne 'not asked for')))
