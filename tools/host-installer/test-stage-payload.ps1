# Standalone tests for Windows PowerShell 5.1, without Pester or a compiler.
# -Work is a NEW directory for tiny text fixtures. Nothing is installed or run.
# Optional second part: check an already staged candidate without changing it.
# Supply -Payload -Version -ProductCode -SettingsReceipt -CorrespondingSource
# and the public -SourceRoot used to assemble it.
[CmdletBinding()]
param(
  [Parameter(Mandatory)][string]$Work,
  [string]$Payload, [string]$Version, [guid]$ProductCode,
  [string]$SettingsReceipt, [string]$CorrespondingSource,
  [string]$SourceRoot
)
$ErrorActionPreference = 'Stop'
if (!$SourceRoot) { $SourceRoot = Join-Path $PSScriptRoot '..\..' }
$stage = Join-Path $PSScriptRoot 'stage-payload.ps1'
$fixture = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Work)
if ($fixture -notmatch '^[A-Za-z]:\\[^:]+$' -or (Test-Path -LiteralPath $fixture)) { throw 'Use a new local fixture directory.' }
$utf8 = [Text.UTF8Encoding]::new($false)
function Get-TestDigest([string]$Path) {
  (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}
function Write-Fixture([string]$Relative, [string]$Text) {
  $file = Join-Path $fixture $Relative
  [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($file))
  [IO.File]::WriteAllText($file, $Text, $utf8)
}
function Write-FixtureJson([string]$Relative, $Value) {
  Write-Fixture $Relative ($Value | ConvertTo-Json -Depth 8 -Compress)
}
function Assert-StageRejection([string]$Name, [hashtable]$Changes, [string]$Pattern) {
  $arguments = $base.Clone()
  foreach ($key in $Changes.Keys) { $arguments[$key] = $Changes[$key] }
  $caught = $null
  try { & $stage @arguments | Out-Null } catch { $caught = $_.Exception.Message }
  if (-not $caught -or $caught -notmatch $Pattern) { throw "Expected rejection for $Name. Received: $caught" }
  if (Test-Path -LiteralPath $base.Out) { throw "Failed preflight published output: $Name" }
  Write-Output "PASS $Name"
}

# Entirely synthetic pins and bytes. No driver, MSI, application or previous
# payload is needed to exercise the real stage script up to the PE checks.
$base = @{
  Version = '1.2.3'
  ProductCode = [guid]::NewGuid()
  NativeDirectory = $fixture
  SettingsBundle = $fixture
  DisplayExe = Join-Path $fixture 'unused'
  VirtualDisplayDriver = $fixture
  NativeDisplayDriver = $fixture
  UsbDriver = $fixture
  WinFspMsi = Join-Path $fixture 'fixture.msi'
  CorrespondingSource = Join-Path $fixture 'unused'
  SourceRoot = $fixture
  Out = Join-Path $fixture 'result'
}
$legacy = 'drivers/virtual_display'
$third = 'apps/windows_host/third_party'
Write-Fixture 'apps/windows_host/CMakeLists.txt' 'project(MultitapHost VERSION 1.2.3 LANGUAGES CXX)'
Write-Fixture 'sample' 'sample'
$valid = Get-TestDigest (Join-Path $fixture 'sample')
$wrong = '0' * 64
foreach ($file in 'MttVDD.dll','MttVDD.inf','mttvdd.cat','fixture.msi',
    "$legacy/LICENSE.upstream.txt","$legacy/vdd_settings.xml","$legacy/README.md",
    'LICENSE',"$third/amf/LICENSE.txt","$third/amf/NOTICE.txt","$third/nvenc/LICENSE.nvEncodeAPI.txt",
    "$third/winfsp/License.txt",'MultitapHost.exe') { Write-Fixture $file 'sample' }
foreach ($name in 'libopus-COPYING.txt','libvirtualdisplay-LICENSE.txt','usbip-win2-LICENSE.txt','x264-COPYING.txt') {
  Write-Fixture "apps/windows_client/assets/licenses/$name" 'sample'
}
$legacyPin = @{ files = @{ 'MttVDD.dll' = $valid; 'MttVDD.inf' = $valid; 'mttvdd.cat' = $valid }; licenseSha256 = $valid; settingsSha256 = $valid }
Write-FixtureJson "$legacy/upstream.json" $legacyPin
$extracted = @{}
foreach ($ext in 'inf','cat','dll','cer') {
  $name = "SunshineVirtualDisplayDriver.$ext"
  Write-Fixture $name 'sample'
  $extracted["driver/$name"] = $valid
}
$nativePin = @{ releaseArchive = @{ extracted = $extracted } }
Write-FixtureJson "$third/libvirtualdisplay/upstream.json" $nativePin
$usbEntries = foreach ($stem in 'usbip2_ude','usbip2_filter') {
  foreach ($ext in 'inf','sys','cat') {
    $name = "$stem.$ext"
    Write-Fixture $name 'sample'
    @{ name = $name; size = 6; sha256 = $valid }
  }
}
Write-FixtureJson "$third/usbip-win2/upstream.json" @{ files = $usbEntries }
$fsp = @{ msi = @{ name = 'winfsp-2.1.25156.msi'; size = 6; sha256 = $valid } }
Write-FixtureJson "$third/winfsp/upstream.json" $fsp

Assert-StageRejection 'existing output' @{ Out = $fixture } 'output already exists'
Assert-StageRejection 'foreign version' @{ Version = '1.2.4' } 'differs from the Host source'
Assert-StageRejection 'missing ProductCode' @{ ProductCode = [guid]::Empty } 'Invalid Host ProductCode'
Assert-StageRejection 'missing display input' @{ VirtualDisplayDriver = (Join-Path $fixture 'absent') } 'MttVDD.dll'
$legacyPin.files['MttVDD.dll'] = $wrong
Write-FixtureJson "$legacy/upstream.json" $legacyPin
Assert-StageRejection 'changed MttVDD' @{} 'SHA-256 mismatch: bin/driver/MttVDD.dll'
$legacyPin.files['MttVDD.dll'] = $valid
Write-FixtureJson "$legacy/upstream.json" $legacyPin
$extracted.Remove('driver/SunshineVirtualDisplayDriver.cer')
Write-FixtureJson "$third/libvirtualdisplay/upstream.json" $nativePin
Assert-StageRejection 'missing Sunshine certificate pin' @{} 'SHA-256 mismatch: bin/native-display-driver/SunshineVirtualDisplayDriver.cer'
$extracted['driver/SunshineVirtualDisplayDriver.cer'] = $valid
Write-FixtureJson "$third/libvirtualdisplay/upstream.json" $nativePin
Write-FixtureJson "$third/usbip-win2/upstream.json" @{ files = @($usbEntries) + @($usbEntries[0]) }
Assert-StageRejection 'duplicate USB pin' @{} 'duplicate USB pin'
$usbEntries[0].sha256 = $wrong
Write-FixtureJson "$third/usbip-win2/upstream.json" @{ files = $usbEntries }
Assert-StageRejection 'changed USB data' @{} 'SHA-256 mismatch: bin/usb-driver'
$usbEntries[0].sha256 = $valid
Write-FixtureJson "$third/usbip-win2/upstream.json" @{ files = $usbEntries }
$fsp.msi.size = 8
Write-FixtureJson "$third/winfsp/upstream.json" $fsp
Assert-StageRejection 'wrong WinFsp length' @{} 'Size mismatch: bin/winfsp'
$fsp.msi.size = 6
Write-FixtureJson "$third/winfsp/upstream.json" $fsp
Assert-StageRejection 'text posing as a Host build' @{} 'Invalid executable: MultitapHost.exe'

if (-not $Payload) { return }
if (-not $Version -or -not $ProductCode -or -not $SettingsReceipt -or -not $CorrespondingSource) {
  throw 'Candidate inspection needs Version, ProductCode, SettingsReceipt and CorrespondingSource.'
}
function Read-TestJson([string]$Path) {
  Get-Content -LiteralPath $Path -Raw -Encoding UTF8 | ConvertFrom-Json
}
function Assert-MatchingBytes([string]$Path, [string]$Digest) {
  if ((Get-TestDigest $Path) -ne $Digest) { throw "Unexpected bytes: $([IO.Path]::GetFileName($Path))" }
}
$Payload = (Resolve-Path -LiteralPath $Payload).Path.TrimEnd('\')
$digests = @(Get-Content -LiteralPath "$Payload.sha256" -Encoding UTF8)
if ($digests.Count -ne 93) { throw 'Digest count mismatch.' }
foreach ($inputFile in (Get-ChildItem -LiteralPath $Payload -Recurse -File -Force)) {
  $path = $inputFile.FullName.Substring($Payload.Length + 1).Replace('\','/')
  if ($digests -cnotcontains ((Get-TestDigest $inputFile.FullName) + '  ' + $path)) { throw "Wrong staged digest: $path" }
}
$bin = Join-Path $Payload 'bin'
. "$PSScriptRoot\host-layout.ps1"
foreach ($swap in 'MultitapHost','MultitapHostTool') {
  $other = if ($swap -eq 'MultitapHost') { 'MultitapHostTool.exe' } else { 'MultitapHost.exe' }
  $errorText = $null
  try { Assert-HostProgramKind (Get-Item -LiteralPath "$bin\$swap.exe") $other }
  catch { $errorText = $_.Exception.Message }
  if ($errorText -ne "Unexpected PE subsystem: $other") { throw "Missed swapped executable: $other" }
  "PASS wrong role for $swap"
}
if (@(Get-ChildItem -LiteralPath $Payload -Force -File -Recurse).Count -ne 93) { throw 'Expected 93 files.' }
$marker = Read-TestJson (Join-Path $Payload 'multitap-host.json')
if ($marker.product -cne 'MultitapHost' -or $marker.service -cne 'MultitapHost' -or $marker.installer -cne 'WindowsInstaller' -or
    $marker.version -cne $Version -or $marker.productCode -cne $ProductCode.ToString('B').ToUpperInvariant() -or
    $marker.upgradeCode -cne '{2E30742F-D372-57A6-B6C2-26D3AC872973}') { throw 'Host identity mismatch.' }
$tool = Get-Item -LiteralPath (Join-Path $bin 'MultitapHostTool.exe')
$pin = Read-TestJson (Join-Path $bin 'signin-diagnostic-tool.json')
if (@($pin.PSObject.Properties.Name).Count -ne 6 -or $pin.schema -cne 'multitap-signin-diagnostic-tool' -or
    $pin.version -ne 1 -or $pin.hostVersion -cne $Version -or $pin.toolFileVersion -cne "$Version.0" -or
    $pin.toolBytes -ne $tool.Length -or $pin.toolSHA256 -cne (Get-TestDigest $tool.FullName)) { throw 'Stale tool metadata.' }
$sourceName = "host-native-corresponding-source-$Version.zip"
Assert-MatchingBytes (Join-Path $bin $sourceName) (Get-TestDigest $CorrespondingSource)
$notice = Get-Content -LiteralPath (Join-Path $bin 'THIRD-PARTY-NOTICES.txt') -Raw -Encoding UTF8
foreach ($text in $sourceName, 'Corresponding source (written offer)', 'Copyright (C) Bill Zissimopoulos', 'COPYING.Multitap.txt') {
  if (-not $notice.Contains($text)) { throw 'Missing notice.' }
}
$legacyInfo = Read-TestJson (Join-Path $SourceRoot 'drivers/virtual_display/upstream.json')
foreach ($item in $legacyInfo.files.PSObject.Properties) { Assert-MatchingBytes (Join-Path $bin "driver/$($item.Name)") $item.Value }
$deps = Join-Path $SourceRoot 'apps/windows_host/third_party'
$displayInfo = Read-TestJson (Join-Path $deps 'libvirtualdisplay/upstream.json')
foreach ($item in $displayInfo.releaseArchive.extracted.PSObject.Properties) {
  if ($item.Name.StartsWith('driver/')) { Assert-MatchingBytes (Join-Path $bin "native-display-$($item.Name)") $item.Value }
}
$usbInfo = Read-TestJson (Join-Path $deps 'usbip-win2/upstream.json')
foreach ($item in $usbInfo.files) { Assert-MatchingBytes (Join-Path $bin "usb-driver/$($item.name)") $item.sha256 }
$fspInfo = Read-TestJson (Join-Path $deps 'winfsp/upstream.json')
Assert-MatchingBytes (Join-Path $bin "winfsp/$($fspInfo.msi.name)") $fspInfo.msi.sha256
$raw = Read-TestJson $SettingsReceipt
if (@($raw.files).Count -ne 57 -or $raw.variant -cne 'HostSettings') { throw 'Invalid settings build inventory.' }
foreach ($item in $raw.files) {
  if ($item.path -match '(^|/)\.\.?(/|$)|[:\\]|^/') { throw 'Invalid receipt path.' }
  if ($item.path -cne 'Multitap.exe') { Assert-MatchingBytes (Join-Path $bin $item.path) $item.sha256 }
}
$settings = Join-Path $bin 'MultitapHostSettings.exe'
if ((Get-Item -LiteralPath $settings).VersionInfo.ProductVersion -cne $raw.version) { throw 'Wrong settings version.' }
. (Join-Path $SourceRoot 'tools/windows-executable-policy.ps1')
Assert-MultitapAdministratorExecutable $settings | Out-Null
Write-Output 'PASS candidate inventory, current tool metadata, notices, 14 pinned inputs, raw settings data and manifest'
