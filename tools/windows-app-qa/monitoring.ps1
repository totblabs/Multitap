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
  if (@(Main-Words) -cmatch '^Stream$') { throw 'the list behind the window is read along with it' }
  Save-Screen 'monitoring-now'; $seen
} -Needed
App-Step 'monitoringHistory' {
  $null = Click-Words $apps '^History$' 10; $seen = [ordered]@{}
  # Today's rows: the connection and the sign-in, both going on.
  $seen.connection = Said 'the connection of today' 15 @((Own 'probe'), "Probe desktop \u00B7 $windows", '\d\d:\d\d ~ Now', 'Ongoing')
  $seen.signIn = Said 'the sign-in of today' 15 @((Own 'probe'), 'Sign-in', $windows, '\d\d:\d\d ~ Now', 'Ongoing') -Without 'Probe desktop'
  Save-Screen 'monitoring-history'; $seen
}
App-Step 'monitoringStatistics' {
  $null = Click-Words $apps '^Statistics$' 10; $seen = [ordered]@{}
  $seen.total = Said 'the total of the people' 15 @('Total .+ \u00B7 Connections [1-9]\d* \u00B7 Sign-ins [1-9]')
  $seen.person = Said 'the account in the statistics' 15 @((Own 'probe'), 'Connections [1-9]\d* \u00B7 Sign-ins [1-9]')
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
