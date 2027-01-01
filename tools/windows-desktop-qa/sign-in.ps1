# Automatic sign-in and a new Windows password (a Host from 1.1.110 on): Host settings has to say that the saved password is the old one.
# It knows by when the password was set and never tries it: Windows counts wrong passwords and locks the account. The requests are the ones
# the page sends, for accounts made here. This Windows may sign in by itself already: that is taken over, as saving on the page does it, and
# not put back. The caller has steps.ps1 and Invoke-Host (run.ps1).
$signInName = 'probe-signin'; $signInRecord = Join-Path $env:ProgramData 'Multitap\Host\private\windows-autologon.dpapi'
function New-Word { 'Pv-' + [guid]::NewGuid().ToString('N').Substring(0, 14) + '-3' }
function Hide-Word([string]$word) { ConvertTo-SecureString $word -AsPlainText -Force }
# Somebody who may sign in here. In its first second the age of a password is 0, and that is no time.
function New-Person([string]$name, [string]$word) {
  if ($word) { $null = New-LocalUser -Name $name -Password (Hide-Word $word) } else { $null = New-LocalUser -Name $name -NoPassword }
  Add-LocalGroupMember -SID S-1-5-32-545 -Member $name; Start-Sleep 2
}
# Windows tells the age in whole seconds: two passwords set within five seconds count as the same one.
function Set-Word([string]$name, [string]$word) { Start-Sleep 7; Set-LocalUser -Name $name -Password (Hide-Word $word); Start-Sleep 2 }
function Read-Person([string]$name, [string]$what) { $v = ([ADSI]"WinNT://./$name,user").Properties[$what].Value; if ($null -eq $v) { throw "Windows tells no $what of $name" }; [int]$v }
# One request at a time gets an answer about automatic sign-in, and an open Host settings window reads its state every few seconds.
function Ask-SignIn([hashtable]$request) {
  foreach ($round in 1..30) { $v = Invoke-Host $request; if ($v.code -ne 'operation_busy' -and $v.autologon.reason -ne 'operation_busy') { return $v }; Start-Sleep -Milliseconds 300 }
  throw "$($request.action): another one was at work each of 30 times"
}
function Read-SignIn { $v = (Ask-SignIn @{ action = 'windowsAutologonStatus' }).autologon; "$($v.state)/$($v.reason)" }
function Need-SignIn([string]$want, [string]$when) { $v = Read-SignIn; if ($v -ne $want) { throw "$when`: $v, not $want" } }
function Change-SignIn([string]$action, [hashtable]$with, [string]$want) {
  $now = (Ask-SignIn @{ action = 'windowsAutologonStatus' }).autologon
  $v = Ask-SignIn (@{ action = $action; operationId = "$([guid]::NewGuid())"; expectedRevision = $now.revision; confirmed = $true; takeOwnership = $now.state -eq 'external' } + $with)
  if ($v.rejected) { throw "$action`: $($v.code)" }; Need-SignIn $want $action
}
function Save-SignIn([string]$name, [string]$word) { Change-SignIn 'windowsAutologonApply' @{ username = $name; password = $word; passwordConfirmation = $word } 'configured/none' }
function End-SignIn { Change-SignIn 'windowsAutologonDisable' @{} 'off/none' }

# The page as its user sees it, opened from the Start menu. It must not promise that a restart signs in.
function Look-AtPage {
  Get-Process MultitapHostSettings -ErrorAction SilentlyContinue | Stop-Process -Force; Start-Process (Join-Path ([Environment]::GetFolderPath('CommonPrograms')) 'Multitap\Multitap Host.lnk')
  $ids = { @(Get-Process MultitapHostSettings -ErrorAction SilentlyContinue | ForEach-Object Id) }
  # A click while the page still reads its first state goes nowhere: it is made again.
  $null = Wait-For 'the page to say that the password was changed' 90 { $null = Click-Words $ids '^Windows sign-in(, needs attention)?(\s|$)' 20; Start-Sleep 2; Find-Words $ids 'Windows password changed' }
  $null = Wait-For 'its button' 10 { Find-Words $ids '^Save the new password' }; Save-Screen 'password-changed'
  # The first words of Host 1.1.124's line, and of the one before it.
  $line = "$((Find-Words $ids 'If Windows (signs out or )?locks').Current.Name)"; if (-not $line) { throw 'the page does not say what to do when Windows locks' }; if ($line -match 'restart signs in') { throw "the page still says: $line" }; $line
}

# After an installation: a changed password is told from the saved one at once, and saving the new one is all it takes.
function Test-SignIn {
  # The test picture lies over everything, and nothing streams any more.
  if ($screen -and -not $screen.HasExited) { Stop-Process -Id $screen.Id -Force }
  $before = Read-SignIn; $one = New-Word; $two = New-Word; New-Person $signInName $one
  $null = Invoke-Host @{ action = 'saveRdpCredentials'; username = $signInName; password = $one; passwordConfirmation = $one }; Save-SignIn $signInName $one
  $had = Read-Person $signInName 'BadPasswordAttempts'; Set-Word $signInName $two
  foreach ($look in 1..3) { Need-SignIn 'needs_update/password_changed' 'after the password was changed' }
  $page = Look-AtPage; $wrong = Read-Person $signInName 'BadPasswordAttempts'; if ($wrong -ne $had) { throw "a password was tried: $had wrong ones before, $wrong after" }
  # Windows asks for another password at the next sign-in: the account needs a look, as ever. What it tells once that is taken back is only written down.
  & net.exe user $signInName /logonpasswordchg:yes | Out-Null; Need-SignIn 'needs_update/account_changed' 'with a new password asked for at the next sign-in'
  & net.exe user $signInName /logonpasswordchg:no | Out-Null; $back = Read-SignIn
  Save-SignIn $signInName $two
  # An account without a password: which time Windows gives it, and what is said once it has one, is written down too.
  $none = try {
    New-Person 'probe-nopass' ''; Save-SignIn 'probe-nopass' ''; $age = Read-Person 'probe-nopass' 'PasswordAge'
    Set-Word 'probe-nopass' (New-Word); "age $age s, with a password then: $(Read-SignIn)"
  } catch { "$_" }
  End-SignIn; Remove-LocalUser $signInName, 'probe-nopass' -ErrorAction SilentlyContinue
  [ordered]@{ before = $before; wrongPasswords = $wrong; page = $page; askedThenTakenBack = $back; withoutPassword = $none }
}

# Around an update: turned on by the earlier Host, automatic sign-in stays on, and nobody is asked for a password again. The record of a Host
# before 1.1.110 does not say when the password was set: one set more than 26 hours after the record was written is another one. The record
# of a later Host says it itself, and then it does not matter when it was written.
function Start-EarlierSignIn { $before = Read-SignIn; $word = New-Word; New-Person $signInName $word; Save-SignIn $signInName $word; [ordered]@{ before = $before; saved = Read-SignIn } }
function Test-EarlierSignIn {
  Need-SignIn 'configured/none' 'after the update'
  $untimed = [version][regex]::Match((Split-Path $From -Leaf), '\d+\.\d+\.\d+').Value -lt [version]'1.1.110'; $want = if ($untimed) { 'needs_update/password_changed' } else { 'configured/none' }
  [IO.File]::SetLastWriteTimeUtc($signInRecord, [DateTime]::UtcNow.AddDays(-2)); Need-SignIn $want 'with the record written two days before the password was set'
  End-SignIn; Remove-LocalUser $signInName; [ordered]@{ afterUpdate = 'configured/none'; recordTwoDaysOlder = $want }
}
