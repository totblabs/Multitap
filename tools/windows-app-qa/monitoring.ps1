# app-monitoring-v1 (run.ps1 -Monitoring): the account is an administrator (PROBE_ROLE=admin at the server) and has a desktop open.
# Its list has "Monitoring": who is signed in and connected now, the day's history and the statistics, read from the real server
# as the administrator page reads them. The desktop is closed, and the window says so by itself. Then an administrator makes
# the account a person: the sign-in ends, the window goes with it, and the list of the person's next sign-in has no Monitoring.
# Read as a screen reader reads it, in the main window alone (the desktop's own window is named after the desktop too). A card
# or a row of the window is ONE name there, its texts on lines of their own; texts beside each other outside a list are one
# name as well. So nothing is looked for as a whole name: a name has to hold every part asked for.
# (Only ASCII in this file: Windows PowerShell reads a file without a mark as ANSI, and a middle dot written here came out as two letters.)
function Main-Words {
  foreach ($id in App-Ids) {
    $of = New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::ProcessIdProperty), $id
    foreach ($window in [Windows.Automation.AutomationElement]::RootElement.FindAll([Windows.Automation.TreeScope]::Children, $of)) {
      if ($window.Current.Name -ne 'Multitap') { continue }
      $window.FindAll([Windows.Automation.TreeScope]::Descendants, [Windows.Automation.Condition]::TrueCondition) | ForEach-Object { $_.Current.Name } | Where-Object { $_ }
    }
  }
}
# The first name that holds every part, and none of -Without; capitals count ("probe" is not "Probe desktop"). Nothing when there is none.
function Row-With([string[]]$parts, [string]$Without = '') {
  foreach ($name in @(Main-Words)) {
    if ($Without -and $name -cmatch $Without) { continue }
    $all = $true; foreach ($part in $parts) { if ($name -cnotmatch $part) { $all = $false; break } }
    if ($all) { return ($name -replace '\s+', ' ') }
  }
}
# Where on the screen the part is whose name holds every part asked for.
function Place-With([string[]]$parts) {
  foreach ($id in App-Ids) {
    $of = New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::ProcessIdProperty), $id
    foreach ($window in [Windows.Automation.AutomationElement]::RootElement.FindAll([Windows.Automation.TreeScope]::Children, $of)) {
      if ($window.Current.Name -ne 'Multitap') { continue }
      foreach ($one in $window.FindAll([Windows.Automation.TreeScope]::Descendants, [Windows.Automation.Condition]::TrueCondition)) {
        $name = $one.Current.Name; if (-not $name) { continue }
        $all = $true; foreach ($part in $parts) { if ($name -cnotmatch $part) { $all = $false; break } }
        if ($all) { return $one.Current.BoundingRectangle }
      }
    }
  }
}
function Said([string]$what, [int]$seconds, [string[]]$parts, [string]$Without = '') {
  try { Wait-For $what $seconds { Row-With $parts -Without $Without } }
  catch { throw "$($_.Exception.Message); wanted in one name: $($parts -join ' , ')$(if ($Without) { " without $Without" }); the names: $((@(Main-Words) | ForEach-Object { $_ -replace '\s+', ' ' } | Select-Object -First 30) -join ' | ')" }
}
# A text of its own, between the ends of a name or white space, and not going on with -not ("Connected" is no part of "Connected now").
function Own([string]$text, [string]$not = '') { "(^|\s)$text$(if ($not) { "(?!$not)" })(\s|$)" }
$windows = 'Windows( \d+\.\d+\.\d+)? \u00B7 127\.0\.0\.1'
# What of the window is still on the screen.
$ofTheWindow = 'Signed in now|Sign-ins today|Connections today|Total .+ \u00B7 Connections \d|Probe desktop \u00B7 Windows'

App-Step 'monitoringNow' {
  # The desktop's window lies over the list: put aside, as a person does who looks at the list.
  [void][ProbeView]::ShowWindow((Session-Window), 6); Start-Sleep 1
  $at = Get-Date; $null = Click-Words $apps '^Monitoring$' 15
  $seen = [ordered]@{}; $seen.tiles = Said 'the monitoring window' 10 @('Signed in now\s+1\b'); $seen.ms = [int]((Get-Date) - $at).TotalMilliseconds
  foreach ($tile in 'Connected now\s+1\b', 'Sign-ins today\s+[1-9]', 'Connections today\s+[1-9]', 'As of \d\d:\d\d:\d\d') { $null = Said "the window says $tile" 10 @($tile) }
  # The account itself, marked as the one who looks, connected to the desktop from a Windows app at this address since a time.
  $seen.person = Said 'the account, connected to the desktop' 10 @((Own 'probe'), (Own 'You'), (Own 'Connected' ' now'), (Own 'Probe desktop' ' \u00B7'), $windows, 'Since \d\d:\d\d')
  $seen.personCard = Said 'the card of the account under the desktops' 10 @('^probe\s', (Own 'You'), (Own 'Connected' ' now'), (Own 'Sign-in'), $windows, 'Since \d\d:\d\d') -Without 'Probe desktop'
  if (@(Main-Words) -cmatch '^Stream$') { throw 'the list behind the window is read along with it' }
  # From 1.1.110 (a server from 1.2.124). How the picture runs, on the desktop's card: its size, and the pictures a second and the rate
  # as the Host says them once a second (the stand-in Host says what it really sent).
  $seen.figures = Said 'the size and the rate of the picture on the card' 25 @((Own 'Probe desktop' ' \u00B7'), '\d{3,4}\u00D7\d{3,4} \u00B7 [1-9]\d*fps \u00B7 \d+(\.\d)?(Mbps|kbps)')
  # They are this Host's own figures: the size of the picture it sends, and a rate it said within its last half minute.
  if ($seen.figures -notmatch '(\d{3,4})\u00D7(\d{3,4}) \u00B7 (\d+)fps \u00B7 (\d+(?:\.\d)?(?:Mbps|kbps))') { throw "no figures in: $($seen.figures)" }
  $shown = [ordered]@{ width = [int]$Matches[1]; height = [int]$Matches[2]; fps = [int]$Matches[3]; rate = $Matches[4] }
  $host0 = State; $seen.hostSaid = $host0.said; $seen.hostSize = $host0.encoded; $seen.shown = $shown
  if ($shown.width -ne [int]$host0.encoded[0] -or $shown.height -ne [int]$host0.encoded[1]) { throw "the card says $($shown.width) by $($shown.height), the Host sends $($host0.encoded -join ' by ')" }
  $rates = @($host0.saidAll | ForEach-Object { [pscustomobject]@{ fps = [int][math]::Round([double]$_.fps, [MidpointRounding]::AwayFromZero); rate = $(if ([double]$_.kbps -ge 1000) { ([double]$_.kbps / 1000).ToString('0.0', [cultureinfo]::InvariantCulture) + 'Mbps' } else { "$([int]$_.kbps)kbps" }) } })
  if (-not @($rates | Where-Object { $_.fps -eq $shown.fps -and $_.rate -ceq $shown.rate }).Count) { throw "the card says $($shown.fps)fps and $($shown.rate); the Host said in its last $($rates.Count) seconds: $(($rates | ForEach-Object { "$($_.fps)fps $($_.rate)" }) -join ', ')" }
  # How many were connected at once today: one now, so the most of today is at least one, with its time.
  $seen.atOnce = Said 'how many were connected at once today' 25 @('At once today', 'Peak [1-9]\d* \u00B7 \d\d:\d\d')
  # The desktop's screen on its card, as its Host gives it to an administrator: the stand-in's small picture, which has the clip's
  # quarters the other way round, inside the card's own place on the screen.
  $card = @((Own 'probe'), (Own 'Probe desktop' ' \u00B7'), 'Since \d\d:\d\d'); $at = Get-Date
  $small = Wait-For 'the screen of the desktop on its card' 60 { $r = Place-With $card; if ($r -and $r.Width -ge 40) { $p = [ProbeView]::Small([int]$r.X, [int]$r.Y, [int]$r.Width, [int]$r.Height); if ($p) { [pscustomobject]@{ x = $p[0]; y = $p[1]; width = $p[2]; height = $p[3]; cardWidth = [int]$r.Width; cardHeight = [int]$r.Height } } } }
  $seen.picture = $small; $seen.pictureMs = [int]((Get-Date) - $at).TotalMilliseconds; $seen.pictures = (State).thumbnails
  if ($small.width * 9 -lt $small.height * 14 -or $small.width * 9 -gt $small.height * 18) { throw "the picture on the card is $($small.width) by $($small.height): not a screen's shape" }
  Save-Screen 'monitoring-now'; $seen
} -Needed
# From 1.1.111. "Larger view" gives the window the whole of the app's own window: its button stands at that window's corner then.
# In a wide window the people and what happened today stand beside the desktops, and the day's list has the start of this
# connection with its time. "Smaller view" brings the first size back, where the steps after this one read the window.
function Main-Place {
  foreach ($id in App-Ids) {
    $of = New-Object Windows.Automation.PropertyCondition ([Windows.Automation.AutomationElement]::ProcessIdProperty), $id
    foreach ($window in [Windows.Automation.AutomationElement]::RootElement.FindAll([Windows.Automation.TreeScope]::Children, $of)) { if ($window.Current.Name -eq 'Multitap') { return $window.Current.BoundingRectangle } }
  }
}
if ([version]((Get-Item $app).VersionInfo.ProductVersion -replace '\+.*') -ge [version]'1.1.111') { App-Step 'monitoringLarge' {
  $seen = [ordered]@{}; $main = Main-Place; if (-not $main) { throw 'no main window' }; $seen.window = "$([int]$main.Width) by $([int]$main.Height)"
  $small = Place-With @('^Larger view$'); if (-not $small) { throw 'the window has no "Larger view"' }
  $at = Get-Date; $null = Click-Words $apps '^Larger view$' 10
  $null = Wait-For 'the larger window' 10 { $r = Place-With @('^Smaller view$'); if ($r -and ($r.Y -lt $small.Y - 4 -or $r.X -gt $small.X + 4)) { $r } }
  # (The window grows over a quarter of a second: read once more when it stands.)
  Start-Sleep 1; $large = Place-With @('^Smaller view$'); if (-not $large) { throw 'the larger window lost its "Smaller view"' }; $seen.ms = [int]((Get-Date) - $at).TotalMilliseconds - 1000
  $seen.button = "$([int]($large.X - $small.X)) to the right, $([int]($small.Y - $large.Y)) up"
  $fromRight = [int](($main.X + $main.Width) - ($large.X + $large.Width)); $fromTop = [int]($large.Y - $main.Y); $seen.fromCorner = "$fromRight from the right, $fromTop from the top"
  if ($fromRight -gt 140 -or $fromTop -gt 140) { throw "the larger window does not reach the corner of the app's window: its button is $($seen.fromCorner)" }
  if (@(Main-Words) -cmatch '^Stream$') { throw 'the list behind the larger window is read along with it' }
  $seen.figures = Said 'the card of the desktop in the larger window' 15 @((Own 'Probe desktop' ' \u00B7'), '\d{3,4}\u00D7\d{3,4} \u00B7 [1-9]\d*fps')
  if ($main.Width -ge 1240) {
    $seen.today = Said 'what happened today, beside the desktops' 15 @('^Today so far$')
    $seen.began = Said 'the start of the connection in the list of the day' 40 @('^\d\d:\d\d\s+probe\s+Connected to Probe desktop$')
    $seen.signedIn = Said 'the sign-in in the list of the day' 15 @('^\d\d:\d\d\s+probe\s+Sign-in \u00B7 Windows$')
    # The people beside them: the account with its connection, in the narrow form of its card.
    $seen.person = Said 'the account beside the desktops' 15 @('^probe\s', (Own 'You'), (Own 'Connected' ' now'), (Own 'Sign-in'), $windows, 'Since \d\d:\d\d') -Without 'Probe desktop'
  } else { $seen.today = 'the window is too narrow for the three parts side by side' }
  Save-Screen 'monitoring-large'
  $null = Click-Words $apps '^Smaller view$' 10
  $null = Wait-For 'the first size again' 10 { $r = Place-With @('^Larger view$'); if ($r -and [math]::Abs($r.X - $small.X) -le 2 -and [math]::Abs($r.Y - $small.Y) -le 2) { $r } }
  $seen
} }
App-Step 'monitoringHistory' {
  $null = Click-Words $apps '^History$' 10; $seen = [ordered]@{}
  # Today's rows: the connection and the sign-in, both going on.
  $seen.connection = Said 'the connection of today' 15 @((Own 'probe'), "Probe desktop \u00B7 $windows", '\d\d:\d\d ~ Now', 'Ongoing')
  $seen.signIn = Said 'the sign-in of today' 15 @((Own 'probe'), 'Sign-in', $windows, '\d\d:\d\d ~ Now', 'Ongoing') -Without 'Probe desktop'
  Save-Screen 'monitoring-history'
  # The same day as a line per person: one person, and on the account's line the connection and the sign-in that go on, each
  # with its words. The list comes back with its button.
  $null = Click-Words $apps '^Timeline$' 10
  $seen.day = Said 'the day in numbers' 15 @('^1 person \u00B7 .+ in total$')
  $seen.bar = Said 'the connection on the line of the account' 15 @('^probe \u00B7 Probe desktop \u00B7 \d\d:\d\d ~ Now \u00B7 .+ \u00B7 Ongoing')
  $seen.line = Said 'the sign-in on the line of the account' 15 @('^probe \u00B7 Sign-in \u00B7 \d\d:\d\d ~ Now \u00B7 .+ \u00B7 Ongoing')
  Save-Screen 'monitoring-timeline'
  $null = Click-Words $apps '^List$' 10; $null = Said 'the list again' 15 @((Own 'probe'), "Probe desktop \u00B7 $windows", '\d\d:\d\d ~ Now', 'Ongoing')
  $seen
}
App-Step 'monitoringStatistics' {
  $null = Click-Words $apps '^Statistics$' 10; $seen = [ordered]@{}
  $seen.total = Said 'the total of the people' 15 @('Total .+ \u00B7 Connections [1-9]\d* \u00B7 Sign-ins [1-9]')
  $seen.person = Said 'the account in the statistics' 15 @((Own 'probe'), 'Connections [1-9]\d* \u00B7 Sign-ins [1-9]')
  # The period in four numbers, each held against the period before (this server has no records of it), and the most at once.
  $seen.tiles = Said 'the four numbers of the period' 20 @('Time connected', 'Connections\s+[1-9]', 'People\s+1\b', 'Peak at once\s+[1-9]', 'None in the prior \d+ days')
  $seen.busiest = Said 'when the most is connected' 20 @('Busiest: \w+ \d{1,2}:00')
  Save-Screen 'monitoring-statistics'
  $null = Click-Words $apps '^By desktop$' 10
  $seen.desktop = Said 'the desktop in the statistics' 15 @((Own 'Probe desktop' ' \u00B7'), 'Connections [1-9]\d* \u00B7 People 1\b')
  Save-Screen 'monitoring-desktops'; $seen
}
# The window reads again by itself: the desktop is closed, and within its 5 seconds the account is only signed in.
App-Step 'monitoringFollows' {
  $null = Click-Words $apps '^Now$' 10; $null = Said 'connected' 10 @((Own 'probe'), (Own 'Connected' ' now'))
  $before = State; $window = Session-Window; [void][ProbeView]::ShowWindow($window, 9); Start-Sleep 1
  [void][ProbeView]::PostMessage($window, 0x10, [IntPtr]::Zero, [IntPtr]::Zero); $null = Wait-For 'the question' 15 { Find-Words $apps '^Disconnect\?' }; Start-Sleep 1; [Probe.Keys]::Press(13, 0)
  $null = Wait-For 'session.stop at the Host' 10 { (State).stops -gt $before.stops }; $at = Get-Date; $seen = [ordered]@{}
  $seen.person = Said 'only signed in' 15 @((Own 'probe'), (Own 'Signed in' ' now')) -Without (Own 'Connected' ' now'); $seen.followedMs = [int]((Get-Date) - $at).TotalMilliseconds
  $null = Said 'nobody connected' 10 @('Connected now\s+0\b')
  $null = Click-Words $apps '^History$' 10; $seen.ended = Said 'the connection that ended, with its time' 40 @((Own 'probe'), "Probe desktop \u00B7 $windows", '\d\d:\d\d ~ \d\d:\d\d')
  Save-Screen 'monitoring-ended'; $seen
}
# An administrator makes the account a person: its sign-in ends and nothing of what was read stays on the screen. The person
# signs in again, and the list has no Monitoring.
App-Step 'monitoringLeaves' {
  Act person; $at = Get-Date
  # The app says that the sign-in ended (OK), or is at its sign-in already; the main window is there and readable either way.
  $first = Wait-For 'the end of the sign-in on the screen' 30 { Find-Words $apps '^OK$|^Sign in$' }; $ms = [int]((Get-Date) - $at).TotalMilliseconds
  $names = @(Main-Words); if (-not $names) { throw 'nothing of the main window can be read' }
  $left = @($names -cmatch $ofTheWindow); if ($left) { throw "still on the screen: $(($left | ForEach-Object { $_ -replace '\s+', ' ' }) -join ' | ')" }
  Save-Screen 'monitoring-left'
  if ($first.Current.Name -match '^OK$') { $null = Click-Words $apps '^OK$' 15; $null = Wait-For 'the sign-in' 20 { Find-Words $apps '^Sign in$' } }
  Sign-In; $null = Wait-For 'the desktop list of the person' 30 { Find-Words $apps '^Stream$' }; Start-Sleep 3
  if (Find-Words $apps '^Monitoring$') { throw 'a person again, and the list still offers Monitoring' }
  Save-Screen 'monitoring-person'; [ordered]@{ goneMs = $ms; said = ($names | ForEach-Object { $_ -replace '\s+', ' ' } | Select-Object -First 12) }
}
