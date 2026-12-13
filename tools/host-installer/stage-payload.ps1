# Windows PowerShell 5.1. Assemble a new Host tree from this checkout and
# explicit build products. No installer, installed program or network lookup.
# NativeDirectory: the tree built by build-native.ps1.
# SettingsBundle: the raw bundle-hostsettings/x.y.z+build directory from
# build-portable-windows.ps1. Keep its matching build receipt outside the bundle.
# DisplayExe: MultitapDisplay.exe built from drivers/virtual_display.
# VirtualDisplayDriver, NativeDisplayDriver and UsbDriver: the directories
# containing the pinned MttVDD, Sunshine and usbip-win2 files respectively.
# WinFspMsi and CorrespondingSource: the original MSI and the new source ZIP.
# The driver fetch tools perform their own signature checks. This offline step
# requires the exact pinned bytes on input and checks them again after copying.
[CmdletBinding()]
param(
  [Parameter(Mandatory)][ValidatePattern('^(0|[1-9][0-9]{0,4})\.(0|[1-9][0-9]{0,4})\.(0|[1-9][0-9]{0,4})$')][string]$Version,
  [Parameter(Mandatory)][guid]$ProductCode,
  [Parameter(Mandatory)][string]$NativeDirectory,
  [Parameter(Mandatory)][string]$SettingsBundle,
  [Parameter(Mandatory)][string]$DisplayExe,
  [Parameter(Mandatory)][string]$VirtualDisplayDriver,
  [Parameter(Mandatory)][string]$NativeDisplayDriver,
  [Parameter(Mandatory)][string]$UsbDriver,
  [Parameter(Mandatory)][string]$WinFspMsi,
  [Parameter(Mandatory)][string]$CorrespondingSource,
  [Parameter(Mandatory)][string]$Out,
  [string]$SettingsReceipt,
  [string]$SourceRoot
)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\host-layout.ps1"
if (!$SourceRoot) { $SourceRoot = Join-Path $PSScriptRoot '..\..' }
$upgradeCode = '{2E30742F-D372-57A6-B6C2-26D3AC872973}'
if ($ProductCode -eq [guid]::Empty -or $ProductCode -eq [guid]$upgradeCode) { throw 'Invalid Host ProductCode.' }
$parts = [version]$Version
if ($parts.Major -gt 255 -or $parts.Minor -gt 255 -or $parts.Build -gt 65535) { throw 'Invalid MSI version.' }
$utf8 = [Text.UTF8Encoding]::new($false)
$plan = @{}

function Get-LocalPayloadPath([string]$Path) {
  $full = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Path)
  if ($full -notmatch '^[a-z]:\\[^:]+$') { throw 'Expected a local filesystem path.' }
  return $full.TrimEnd('\')
}

function Get-PayloadInput([string]$Path) {
  $file = Get-Item -LiteralPath (Get-LocalPayloadPath $Path) -Force
  if ($file -isnot [IO.FileInfo] -or $file.Length -lt 1 -or ($file.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
    throw "Missing, empty or redirected input: $($file.Name)"
  }
  return $file
}

function Read-PayloadJson([string]$Path) {
  $file = Get-PayloadInput $Path
  return [IO.File]::ReadAllText($file.FullName) | ConvertFrom-Json
}

function Get-PayloadDigest([string]$Path) {
  return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

# Destinations come from this script. Never use input file names or arbitrary
# paths from an external directory or build receipt to choose what to package.
function Add-PayloadFile([string]$Name, [string]$Path, [string]$Expected, [long]$Size) {
  if ($plan.ContainsKey($Name)) { throw "Duplicate payload file: $Name" }
  $file = Get-PayloadInput $Path
  if ($PSBoundParameters.ContainsKey('Size') -and $file.Length -ne $Size) { throw "Size mismatch: $Name" }
  $hash = Get-PayloadDigest $file.FullName
  if ($PSBoundParameters.ContainsKey('Expected') -and ($Expected -notmatch '^[a-f0-9]{64}$' -or $hash -ne $Expected)) {
    throw "SHA-256 mismatch: $Name"
  }
  $plan[$Name] = [pscustomobject]@{ source = $file.FullName; bytes = $file.Length; sha256 = $hash }
}

function Assert-HostImage([string]$Path, [string]$Name) {
  $file = Get-PayloadInput $Path
  Assert-HostProgramKind $file $Name
  if ($Name -eq 'MultitapDisplay.exe') { return } # Separate helper version.
  $info = $file.VersionInfo
  $numeric = "$($info.FileMajorPart).$($info.FileMinorPart).$($info.FileBuildPart)"
  if ($info.ProductName -cne 'Multitap Host' -or $numeric -cne $Version) { throw "Wrong Host build: $Name" }
  if ($Name -eq 'MultitapHostSettings.exe') {
    if ($info.OriginalFilename -cne $Name -or $info.FilePrivatePart -lt 20000 -or
        $info.ProductVersion -cne "$Version+$($info.FilePrivatePart)") { throw 'Wrong Host settings build.' }
  } elseif ($info.ProductVersion -cne $Version -or $info.FilePrivatePart -ne 0) { throw "Wrong native Host version: $Name" }
}

$destination = Get-LocalPayloadPath $Out
if ((Test-Path -LiteralPath $destination) -or (Test-Path -LiteralPath "$destination.sha256")) { throw 'Payload output already exists.' }
$root = Get-LocalPayloadPath $SourceRoot
$native = Get-LocalPayloadPath $NativeDirectory
$settings = Get-LocalPayloadPath $SettingsBundle
$third = Join-Path $root 'apps\windows_host\third_party'
$licences = Join-Path $root 'apps\windows_client\assets\licenses'
$display = Join-Path $root 'drivers\virtual_display'
$tooling = Join-Path $root 'tools'
$project = [IO.File]::ReadAllText((Get-PayloadInput (Join-Path $root 'apps\windows_host\CMakeLists.txt')).FullName)
if ($project -cnotmatch ('project\(MultitapHost VERSION ' + [regex]::Escape($Version) + '\s')) {
  throw 'The requested version differs from the Host source.'
}

# Check the vendor inputs first. No other file in these directories is taken.
$legacy = Read-PayloadJson (Join-Path $display 'upstream.json')
foreach ($name in 'MttVDD.dll','MttVDD.inf','mttvdd.cat') {
  Add-PayloadFile "bin/driver/$name" (Join-Path $VirtualDisplayDriver $name) $legacy.files.$name
}
Add-PayloadFile 'bin/driver/LICENSE.upstream.txt' (Join-Path $display 'LICENSE.upstream.txt') $legacy.licenseSha256
Add-PayloadFile 'bin/driver/vdd_settings.xml' (Join-Path $display 'vdd_settings.xml') $legacy.settingsSha256
Add-PayloadFile 'bin/driver/upstream.json' (Join-Path $display 'upstream.json')
Add-PayloadFile 'bin/README.VirtualDisplay.md' (Join-Path $display 'README.md')

$sunshine = Read-PayloadJson (Join-Path $third 'libvirtualdisplay\upstream.json')
foreach ($ext in 'inf','cat','dll','cer') {
  $name = "SunshineVirtualDisplayDriver.$ext"
  $entry = "driver/$name"
  Add-PayloadFile "bin/native-display-driver/$name" (Join-Path $NativeDisplayDriver $name) $sunshine.releaseArchive.extracted.$entry
}

$usb = Read-PayloadJson (Join-Path $third 'usbip-win2\upstream.json')
foreach ($driver in 'usbip2_ude','usbip2_filter') {
  foreach ($ext in 'inf','sys','cat') {
    $name = "$driver.$ext"
    $pin = @($usb.files | Where-Object { $_.name -ceq $name })
    if ($pin.Count -ne 1) { throw "Missing or duplicate USB pin: $name" }
    Add-PayloadFile "bin/usb-driver/$name" (Join-Path $UsbDriver $name) $pin[0].sha256 $pin[0].size
  }
}
Add-PayloadFile 'bin/usb-driver/upstream.json' (Join-Path $third 'usbip-win2\upstream.json')
$fsp = Read-PayloadJson (Join-Path $third 'winfsp\upstream.json')
if ($fsp.msi.name -cne 'winfsp-2.1.25156.msi') { throw 'Update the WinFsp layout and notices for this version.' }
Add-PayloadFile 'bin/winfsp/winfsp-2.1.25156.msi' $WinFspMsi $fsp.msi.sha256 $fsp.msi.size
Add-PayloadFile 'bin/winfsp/upstream.json' (Join-Path $third 'winfsp\upstream.json')

Add-PayloadFile 'bin/COPYING.Multitap.txt' (Join-Path $root 'LICENSE')
Add-PayloadFile 'bin/COPYING.amf.txt' (Join-Path $third 'amf\LICENSE.txt')
Add-PayloadFile 'bin/NOTICE.amf.txt' (Join-Path $third 'amf\NOTICE.txt')
Add-PayloadFile 'bin/COPYING.nvenc.txt' (Join-Path $third 'nvenc\LICENSE.nvEncodeAPI.txt')
Add-PayloadFile 'bin/COPYING.winfsp.txt' (Join-Path $third 'winfsp\License.txt')
Add-PayloadFile 'bin/COPYING.libopus.txt' (Join-Path $licences 'libopus-COPYING.txt')
Add-PayloadFile 'bin/COPYING.libvirtualdisplay.txt' (Join-Path $licences 'libvirtualdisplay-LICENSE.txt')
Add-PayloadFile 'bin/COPYING.usbip-win2.txt' (Join-Path $licences 'usbip-win2-LICENSE.txt')
Add-PayloadFile 'bin/COPYING.x264.txt' (Join-Path $licences 'x264-COPYING.txt')

foreach ($name in 'MultitapHost.exe','MultitapHostTool.exe') {
  Add-PayloadFile "bin/$name" (Join-Path $native $name)
  Assert-HostImage $plan["bin/$name"].source $name
}
Add-PayloadFile 'bin/MultitapDisplay.exe' $DisplayExe
Assert-HostImage $plan['bin/MultitapDisplay.exe'].source 'MultitapDisplay.exe'

# The raw build receipt came from build-portable-windows.ps1 after checking the
# x64 VC runtime. Its local input paths must never enter the payload.
$rawExe = Join-Path $settings 'Multitap.exe'
Assert-HostImage $rawExe 'MultitapHostSettings.exe'
$label = (Get-Item -LiteralPath $rawExe).VersionInfo.ProductVersion
if (-not $SettingsReceipt) {
  $artifactRoot = Split-Path -Parent (Split-Path -Parent $settings)
  $SettingsReceipt = Join-Path $artifactRoot "hostsettings-$label-build-receipt.json"
}
$receipt = Read-PayloadJson $SettingsReceipt
if ($receipt.schemaVersion -ne 1 -or $receipt.variant -cne 'HostSettings' -or $receipt.version -cne $label -or
    $receipt.originalFilename -cne 'MultitapHostSettings.exe' -or $receipt.productName -cne 'Multitap Host' -or
    $receipt.rawBundle -isnot [bool] -or -not $receipt.rawBundle -or
    $receipt.verifiedVcRuntime -isnot [bool] -or -not $receipt.verifiedVcRuntime) { throw 'Invalid Host settings build receipt.' }

# The MSI has an explicit inventory. Review an asset change before changing
# this list, the receipt check and the MSI together.
$bundleNames = @'
concrt140.dll
flutter_windows.dll
msvcp140.dll
msvcp140_1.dll
msvcp140_2.dll
msvcp140_atomic_wait.dll
msvcp140_codecvt_ids.dll
Multitap.exe
vccorlib140.dll
vcruntime140.dll
vcruntime140_1.dll
vcruntime140_threads.dll
data/app.so
data/icudtl.dat
data/flutter_assets/AssetManifest.bin
data/flutter_assets/FontManifest.json
data/flutter_assets/NativeAssetsManifest.json
data/flutter_assets/NOTICES.Z
data/flutter_assets/assets/backgrounds/alpine-daylight-night.jpg
data/flutter_assets/assets/backgrounds/alpine-daylight.png
data/flutter_assets/assets/backgrounds/alpine-daylight.provenance.txt
data/flutter_assets/assets/backgrounds/alpine-dusk-day.jpg
data/flutter_assets/assets/backgrounds/alpine-dusk.png
data/flutter_assets/assets/fonts/Pretendard-Bold.otf
data/flutter_assets/assets/fonts/Pretendard-LICENSE.txt
data/flutter_assets/assets/fonts/Pretendard-Medium.otf
data/flutter_assets/assets/fonts/Pretendard-Regular.otf
data/flutter_assets/assets/fonts/Pretendard-SemiBold.otf
data/flutter_assets/assets/licenses/AGPL-3.0.txt
data/flutter_assets/assets/licenses/AMF-LICENSE.txt
data/flutter_assets/assets/licenses/android_native_notices.json
data/flutter_assets/assets/licenses/Host-THIRD-PARTY-NOTICES.txt
data/flutter_assets/assets/licenses/host_native_notices.json
data/flutter_assets/assets/licenses/libopus-COPYING.txt
data/flutter_assets/assets/licenses/libvirtualdisplay-LICENSE.txt
data/flutter_assets/assets/licenses/MaterialIcons-CC-BY-4.0.txt
data/flutter_assets/assets/licenses/MaterialIcons-NOTICE.txt
data/flutter_assets/assets/licenses/Microsoft-VC-Runtime-LICENSE.txt
data/flutter_assets/assets/licenses/native_notices.json
data/flutter_assets/assets/licenses/nvEncodeAPI-LICENSE.txt
data/flutter_assets/assets/licenses/Pretendard-LICENSE.txt
data/flutter_assets/assets/licenses/qr-NOTICE.txt
data/flutter_assets/assets/licenses/SunshineVirtualDisplayDriver-LICENSE.txt
data/flutter_assets/assets/licenses/usb-ids-NOTICE.txt
data/flutter_assets/assets/licenses/UsbDk-LICENSE.txt
data/flutter_assets/assets/licenses/usbip-win2-LICENSE.txt
data/flutter_assets/assets/licenses/VirtualDisplayDriver-LICENSE.txt
data/flutter_assets/assets/licenses/WebView2-LICENSE.txt
data/flutter_assets/assets/licenses/WebView2-NOTICE.txt
data/flutter_assets/assets/licenses/WinFsp-License.txt
data/flutter_assets/assets/licenses/x264-COPYING.txt
data/flutter_assets/fonts/MaterialIcons-Regular.otf
data/flutter_assets/shaders/ink_sparkle.frag
data/flutter_assets/shaders/stretch_effect.frag
data/licenses/libopus-COPYING.txt
data/licenses/WebView2-LICENSE.txt
data/licenses/WebView2-NOTICE.txt
'@
$names = @($bundleNames -split '\s+' | Where-Object { $_ })
if ($names.Count -ne 57 -or @($receipt.files).Count -ne $names.Count) { throw 'Unexpected Host settings receipt inventory.' }
$seen = @{}
foreach ($item in $receipt.files) {
  if ($item.path -isnot [string] -or $item.path -cnotin $names -or $seen.ContainsKey($item.path)) { throw 'Unexpected or duplicate receipt path.' }
  $seen[$item.path] = $item
}
foreach ($name in $names) {
  $item = $seen[$name]
  $target = if ($name -ceq 'Multitap.exe') { 'MultitapHostSettings.exe' } else { $name }
  Add-PayloadFile "bin/$target" (Join-Path $settings $name) $item.sha256 $item.bytes
}

$zipName = "host-native-corresponding-source-$Version.zip"
Add-PayloadFile "bin/$zipName" $CorrespondingSource
. (Join-Path $PSScriptRoot 'source-archive.ps1')
Assert-HostSourceArchive -Path $plan["bin/$zipName"].source -Version $Version
if ($plan.Count -ne 90) { throw 'Unexpected number of payload inputs.' }

# Three generated files. The tool digest describes the exact sibling executable.
$marker = Get-HostIdentityJson $Version $ProductCode
$tool = $plan['bin/MultitapHostTool.exe']
if ($tool.bytes -gt 128MB) { throw 'Diagnostic tool exceeds its metadata limit.' }
$metadata = [ordered]@{
  schema = 'multitap-signin-diagnostic-tool'
  version = 1
  hostVersion = $Version
  toolFileVersion = "$Version.0"
  toolBytes = $tool.bytes
  toolSHA256 = $tool.sha256
}
$template = [IO.File]::ReadAllText((Join-Path $PSScriptRoot 'host-notices.txt.in'))
$notice = $template.Replace('@VERSION@', $Version)
if (-not $notice.Contains($zipName) -or -not $notice.Contains('Corresponding source (written offer)') -or
    -not $notice.Contains($fsp.copyrightNotice)) { throw 'Incomplete Host notices.' }

# Reserve an unused directory. Windows may keep an executable open during a
# resource check, so do not rename the directory after filling it. Only a
# complete digest list written last makes this tree usable for MSI creation.
$work = (New-Item -ItemType Directory -Path $destination).FullName
foreach ($name in $plan.Keys) {
  $item = $plan[$name]
  $target = Join-Path $work $name
  [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($target))
  [IO.File]::Copy($item.source, $target, $false)
  if ((Get-PayloadDigest $target) -cne $item.sha256) { throw "Copy mismatch: $name" }
}

# Touch only the staged copy of the unsigned Flutter executable. All vendor
# files, the raw Flutter build and the two native Host executables stay intact.
$exe = Join-Path $work 'bin\MultitapHostSettings.exe'
& (Join-Path $tooling 'set-executable-icon.ps1') -Executable $exe -Icon (Join-Path $root 'apps\windows_host\resources\host.ico') | Out-Null
& (Join-Path $tooling 'set-executable-manifest-level.ps1') -Executable $exe -Level requireAdministrator | Out-Null
. (Join-Path $tooling 'windows-executable-policy.ps1')
Assert-MultitapAdministratorExecutable $exe | Out-Null
Assert-HostImage $exe 'MultitapHostSettings.exe'
[IO.File]::WriteAllText((Join-Path $work 'multitap-host.json'), $marker, $utf8)
[IO.File]::WriteAllText((Join-Path $work 'bin\signin-diagnostic-tool.json'), ($metadata | ConvertTo-Json -Compress), $utf8)
[IO.File]::WriteAllText((Join-Path $work 'bin\THIRD-PARTY-NOTICES.txt'), $notice, $utf8)
# Keep the manifest beside the directory, outside the installation tree.
$entries = @(Get-ChildItem -LiteralPath $work -Recurse -Force -File | Sort-Object FullName)
if ($entries.Count -ne 93) { throw 'Unexpected staged file count.' }
$lines = foreach ($entry in $entries) {
  (Get-PayloadDigest $entry.FullName) + '  ' + $entry.FullName.Substring($work.Length + 1).Replace('\','/')
}
$stream = [IO.File]::Open("$destination.sha256", 'CreateNew', 'Write', 'None')
try {
  $bytes = $utf8.GetBytes(($lines -join [Environment]::NewLine) + [Environment]::NewLine)
  $stream.Write($bytes, 0, $bytes.Length)
} finally { $stream.Dispose() }
[pscustomobject]@{ version = $Version; productCode = $ProductCode.ToString('B').ToUpperInvariant(); files = 93; pinnedPrerequisites = 14 }
