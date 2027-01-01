# minutes: 75
# modern standby
# The virtual display's driver on a Windows 11 that never had one, nothing made ready for it. First as a person does it: the installer, and the one question in
# the Host settings that open by themselves ("Trust and install"). Does the driver come, does its monitor come up, which certificates are new? Removed again:
# is the display, the driver and the certificate gone? Installed once more, then only the driver and its certificate taken away by hand, and asked for by the
# request that the button in Host settings sends.
Get-Service WpnUserService* -ErrorAction SilentlyContinue | Stop-Service -Force -ErrorAction SilentlyContinue
$Out = (New-Item -ItemType Directory -Force C:\out\driver).FullName; $windows = 'Windows 11'; $bin = "$env:ProgramFiles\Multitap\Host\bin"; $mark = '37E100B2B382866FA7CE04EE33FE53DF53AEDC6D'; $script:bad = @(); $script:good = 0
. C:\work\repo\tools\windows-desktop-qa\steps.ps1
function Judge([bool]$yes, [string]$what) { if ($yes) { $script:good++; Say "ok      $what" } else { $script:bad += $what; Say "FAILED  $what" } }
function Get-Stores { $all = @{}; foreach ($name in 'Root', 'TrustedPublisher') { $key = "HKLM:\SOFTWARE\Microsoft\SystemCertificates\$name"; $all[$name] = if (Test-Path $key) { @(Get-ChildItem "$key\Certificates" -ErrorAction SilentlyContinue | ForEach-Object PSChildName) } else { $null } }; $all }
function Say-Stores([string]$when, $now) { Say "$when`: $(($now.Keys | Sort-Object | ForEach-Object { "$_ $(if ($null -eq $now[$_]) { 'does not exist' } else { "has $(@($now[$_]).Count)$(if (@($now[$_]) -contains $mark) { ', the one of the driver among them' })" })" }) -join '; ')" }
# What is new in both stores since the start; the store of trusted publishers itself may be new too.
function Get-New($now) { foreach ($name in 'Root', 'TrustedPublisher') { foreach ($one in @($now[$name])) { if ($one -and @($script:fresh[$name]) -notcontains $one) { "$name $one" } } } }
function Get-Left { $left = @(); $nodes = @(Get-PnpDevice -Class Display -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -like 'ROOT\DISPLAY\*' }); if ($nodes) { $left += "display $($nodes.InstanceId -join ', ')" }
  $packages = @((& pnputil.exe /enum-drivers) -match 'sunshinevirtualdisplaydriver\.inf'); if ($packages) { $left += "$($packages.Count) driver package(s)" }; $new = @(Get-New (Get-Stores)); if ($new) { $left += "certificates $($new -join ', ')" }; if (Get-Service MultitapHost -ErrorAction SilentlyContinue) { $left += 'the service' }; $left -join '; ' }
function Read-Display { ((Ask-Host @{ action = 'prerequisiteStatus' }) -split "`n" | Select-Object -Last 1 | ConvertFrom-Json).prerequisites }
function Wait-Ready([int]$seconds) { $end = (Get-Date).AddSeconds($seconds); do { Start-Sleep 2; $v = Read-Display } until (($v.display.state -eq 'ready' -and $v.winfsp.installed) -or (Get-Date) -gt $end); $v }
function Install-It([string]$round) {
  $file = Get-HostInstaller; $setup = Start-Process $file -PassThru; if (-not $setup.WaitForExit(600000)) { Judge $false "$round`: the installer did not end within 10 minutes"; return }; for ($i = 0; $i -lt 60 -and (Get-Service MultitapHost -ErrorAction SilentlyContinue).Status -ne 'Running'; $i++) { Start-Sleep 1 }
  Say "$round`: $(Split-Path $file -Leaf) sha256 $((Get-FileHash $file).Hash)"; Judge ($setup.ExitCode -eq 0 -and (Get-Service MultitapHost).Status -eq 'Running') "$round`: installer exit $($setup.ExitCode), Host $((Get-Item "$bin\MultitapHost.exe").VersionInfo.ProductVersion), service $((Get-Service MultitapHost).Status)"
  $settings = Wait-For 'Host settings to open by itself' 60 { Get-Process MultitapHostSettings | Where-Object MainWindowHandle -ne 0 }; Say "$round, before the question: $((Read-Display).display | ConvertTo-Json -Compress)"; Save-Screen "$round-before"; Send "$Out\$round-before.png" "$round-before.png"
  $pressed = Click-Words @($settings.Id) '^Trust and install$' 60; $at = Get-Date; $v = Wait-Ready 240; Judge ($v.display.state -eq 'ready' -and $v.winfsp.installed) "$round`: `"$pressed`" pressed, after $([int]((Get-Date) - $at).TotalSeconds) s the driver is $($v.display | ConvertTo-Json -Compress), WinFsp $($v.winfsp.installed)"
  Save-Screen "$round-after"; Send "$Out\$round-after.png" "$round-after.png" }
function Test-Installed([string]$round) {
  $now = Get-Stores; Say-Stores $round $now; $new = @(Get-New $now); Judge ($null -ne $now['TrustedPublisher'] -and $new.Count -eq 2 -and -not @($new -notlike "* $mark").Count) "$round`: the store of trusted publishers is there, and the only new certificate in both stores is the driver's [$($new -join ', ')]"
  for ($i = 0; $i -lt 30 -and -not ($monitors = @(Get-PnpDevice -Class Monitor -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.FriendlyName -like '*Multitap*' -and $_.Status -eq 'OK' })); $i++) { Start-Sleep 1 }
  $card = @(Get-PnpDevice -Class Display -PresentOnly | Where-Object { $_.InstanceId -like 'ROOT\DISPLAY\*' }); Judge ($card.Count -eq 1 -and $card[0].Status -eq 'OK' -and $monitors.Count) "$round`: the display $($card.FriendlyName -join ', ') $($card.Status -join ', ') with $($monitors.FriendlyName -join ', ')"
  # Its monitor comes up: the machine's own display is taken away, and Windows draws on the virtual one.
  $real = @(Get-PnpDevice -Class Display -PresentOnly | Where-Object { $_.InstanceId -notlike 'ROOT\DISPLAY\*' -and $_.Status -eq 'OK' }); foreach ($one in $real) { Disable-PnpDevice -InstanceId $one.InstanceId -Confirm:$false }; Start-Sleep 10
  Look "$round-only" 'win,g,d'; $seen = @(Get-Content "C:\out\$round-only-steps.log") -match ' (g|d): '; Judge (@($seen -match ', (\d{3,}) colours').Count -eq 2) "$round`: Windows draws on the virtual monitor alone: $($seen -join ' / ')"
  foreach ($one in $real) { Enable-PnpDevice -InstanceId $one.InstanceId -Confirm:$false }; Start-Sleep 8 }
function Remove-It([string]$round) {
  Get-Process MultitapHostSettings -ErrorAction SilentlyContinue | Stop-Process -Force; $entry = @(Get-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\*' | Where-Object DisplayName -like 'Multitap*Host*')
  $gone = Start-Process msiexec.exe -ArgumentList '/x', $entry[0].PSChildName, '/passive', '/norestart', '/l*v', "C:\out\$round.log" -PassThru; if (-not $gone.WaitForExit(600000)) { $gone.Kill() }; Start-Sleep 5; $left = Get-Left; Judge ($gone.ExitCode -eq 0 -and -not $left) "$round`: exit $($gone.ExitCode), left behind: [$left]"; Say-Stores $round (Get-Stores) }

$script:fresh = Get-Stores; Say-Stores 'a fresh Windows' $script:fresh; $was = Get-Left; if ($was) { Say "already here: $was" }; if ($null -ne $script:fresh['TrustedPublisher']) { Say 'NOTE: this Windows has a store of trusted publishers already' }
try { Install-It 'installed'; Test-Installed 'installed'; Remove-It 'removed'
  Install-It 'again'; $v = (Read-Display).display; Get-Process MultitapHostSettings -ErrorAction SilentlyContinue | Stop-Process -Force
  # Only the driver and its certificate go, by Windows' own tools; the Host stays.
  Stop-Service MultitapHost -Force; foreach ($one in @(Get-PnpDevice -Class Display | Where-Object { $_.InstanceId -like 'ROOT\DISPLAY\*' })) { & pnputil.exe /remove-device $one.InstanceId | Out-Null }
  foreach ($one in @(Get-WindowsDriver -Online | Where-Object { $_.OriginalFileName -like '*sunshinevirtualdisplaydriver.inf' })) { & pnputil.exe /delete-driver $one.Driver /uninstall /force | Out-Null }
  foreach ($name in 'Root', 'TrustedPublisher') { Remove-Item "HKLM:\SOFTWARE\Microsoft\SystemCertificates\$name\Certificates\$mark" -Recurse -Force -ErrorAction SilentlyContinue }; Remove-Item 'HKLM:\SOFTWARE\Microsoft\SystemCertificates\TrustedPublisher' -Recurse -Force -ErrorAction SilentlyContinue
  Start-Service MultitapHost; Start-Sleep 5; $v = (Read-Display).display; Say-Stores 'the driver taken away by hand' (Get-Stores); Judge ($v.state -ne 'ready') "taken away by hand, the Host says $($v | ConvertTo-Json -Compress)"
  $answer = Ask-Host @{ action = 'installNativeDisplay'; confirmed = $true; trustConfirmed = $true }; $v = Wait-Ready 60; Judge ($v.display.state -eq 'ready') "the button's own request: $answer, now $($v.display | ConvertTo-Json -Compress)"; Test-Installed 'by-the-button'; Remove-It 'removed-again'
} catch { Judge $false "the job broke off: $_ $($_.ScriptStackTrace -split "`n" | Select-Object -First 1)" }
Say $(if ($script:bad.Count) { "FAILED fresh11: $($script:bad.Count) of $($script:bad.Count + $script:good) checks`n  $($script:bad -join "`n  ")" } else { "PASSED fresh11: $script:good of $script:good checks" }); [int]($script:bad.Count -gt 0)
