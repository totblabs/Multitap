# Builds the Host's corresponding-source archive (bin\host-native-corresponding-source-<version>.zip)
# from nothing but the tree and the pinned build inputs:
#   - the git-tracked files of one commit that the Host's programs are built from, byte for byte;
#   - the third-party sources the build takes from .tools, each checked against its pin in the tree:
#     the x264 checkout, the libopus tarball and the libvirtualdisplay source archive.
# The working tree must equal the commit in those folders (the programs are built from the working tree).
#   powershell -ExecutionPolicy Bypass -File tools\release\host-corresponding-source.ps1 -Version 1.1.0 -Out <new zip>
# Run before stage-payload.ps1. No existing Host package is required.
param(
  [Parameter(Mandatory)][ValidatePattern('^\d+\.\d+\.\d+$')][string]$Version,
  [Parameter(Mandatory)][string]$Out,
  [string]$Commit = 'HEAD',
  [string]$ToolRoot = ''
)
$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
if ($ToolRoot) { $ToolRoot = (Resolve-Path -LiteralPath $ToolRoot).Path }
else { $ToolRoot = Join-Path $root '.tools' }
$Out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
if (Test-Path -LiteralPath $Out) { throw "exists: $Out" }
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$git = Join-Path $ToolRoot 'git\cmd\git.exe'; if (-not (Test-Path -LiteralPath $git)) { $git = 'git' }

# What the Host's programs are built from.
$paths = @(
  'LICENSE',
  # MultitapHost.exe, MultitapHostTool.exe, the installer EXE and their fixtures.
  'apps/windows_host', 'native', 'drivers/display_bridge', 'drivers/virtual_display',
  'tools/host-transport-qa', 'tools/capture-cache-qa', 'tools/windows-autologon-hooks-qa',
  'server/test/fixtures/usb-descriptor-vectors.json',
  # MultitapHostSettings.exe (the Flutter program in Host-settings mode) and the client sources the Host CMake compiles.
  ':(glob)apps/windows_client/*', 'apps/windows_client/lib', 'apps/windows_client/assets', 'apps/windows_client/windows',
  'apps/windows_client/third_party', 'apps/windows_client/test/native',
  # Build and packaging scripts, the icon source, the scripts that fetch the pinned third-party files.
  'tools/host-installer', 'tools/release/host-corresponding-source.ps1', 'tools/release/host-installer-receipt.ps1',
  'tools/build-portable-windows.ps1', 'tools/copy-vc-runtime.ps1', 'tools/set-executable-icon.ps1',
  'tools/set-executable-manifest-level.ps1', 'tools/windows-executable-policy.ps1', 'tools/icons',
  'tools/build-virtual-display.ps1', 'tools/fetch-libvirtualdisplay.ps1', 'tools/fetch-winfsp.ps1', 'tools/fetch-usb-drivers.ps1')

$commitId = (& $git -C $root rev-parse --verify "$Commit^{commit}"); if ($LASTEXITCODE) { throw "no commit: $Commit" }
# The development repository also archives two release scripts. Its tracked export
# policy never ships in the public repository. A local file cannot select this mode.
$operatorScripts = @('tools/release/host-msi-package.ps1', 'tools/release/host-first-install-gate.ps1')
$policy = 'tools/oss/publish-allowlist.json'
$layout = @(& $git -C $root ls-tree -r --name-only $commitId -- $policy docs/building.md)
if ($LASTEXITCODE) { throw 'could not determine the source layout of the commit' }
$development = $layout -ccontains $policy
if ($development) {
  if ($layout -ccontains 'docs/building.md') { throw 'mixed development and public source layouts' }
  $paths += $operatorScripts
}
& $git -C $root diff --quiet $commitId -- @paths
if ($LASTEXITCODE) { throw "the working tree differs from $Commit in the Host's sources: commit first" }
$untracked = @(& $git -C $root ls-files --others --exclude-standard -- @paths)
if ($LASTEXITCODE -or $untracked.Count) { throw "untracked files in the Host's sources: $($untracked -join ', ')" }

function Sha256([string]$path) { (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant() }
function Pin([string]$file, [string]$pattern) {
  $m = [regex]::Match((Get-Content -LiteralPath (Join-Path $root $file) -Raw), $pattern)
  if (-not $m.Success) { throw "pin not found in $file" }; $m.Groups[1].Value
}
$hostVersion = Pin 'apps\windows_host\CMakeLists.txt' '(?m)^project\(MultitapHost VERSION ([0-9]+\.[0-9]+\.[0-9]+)\s'
if ($Version -cne $hostVersion) { throw "Host version $Version differs from the source version $hostVersion" }
# x264: the checkout the build compiles, exactly the pinned commit with no other file (the same check as x264.cmake).
$x264 = Join-Path $ToolRoot 'x264'
$x264Commit = Pin 'apps\windows_host\third_party\x264\x264.cmake' 'set\(MULTITAP_X264_COMMIT "([0-9a-f]{40})"\)'
Remove-Item Env:GIT_INDEX_FILE -ErrorAction SilentlyContinue   # another repository: never with this one's index
$x264Head = & $git -C $x264 rev-parse HEAD; if ($LASTEXITCODE) { throw 'x264 checkout not found' }
$x264Extra = & $git -C $x264 status --porcelain --ignored; if ($LASTEXITCODE) { throw 'git status of the x264 checkout failed' }
if ($x264Head -ne $x264Commit -or $x264Extra) { throw "x264 checkout is not the unmodified pinned commit $x264Commit" }
# libopus: the release tarball the build unpacks.
$opusVersion = Pin 'native\third_party\opus\opus.cmake' 'set\(MULTITAP_OPUS_VERSION "([0-9.]+)"\)'
$opusSha = Pin 'native\third_party\opus\opus.cmake' 'set\(MULTITAP_OPUS_SHA256 "([0-9a-f]{64})"\)'
$opus = Join-Path $ToolRoot "opus\$opusVersion\opus-$opusVersion.tar.gz"
if ((Sha256 $opus) -ne $opusSha) { throw 'libopus tarball does not match its pin' }
# libvirtualdisplay: the source archive tools\fetch-libvirtualdisplay.ps1 downloads and extracts for the build.
$sdkPin = (Get-Content -LiteralPath (Join-Path $root 'apps\windows_host\third_party\libvirtualdisplay\upstream.json') -Raw -Encoding UTF8 | ConvertFrom-Json).sourceArchive
$sdk = Join-Path $ToolRoot "libvirtualdisplay\downloads\$($sdkPin.name)"
if ((Sha256 $sdk) -ne $sdkPin.sha256) { throw 'libvirtualdisplay source archive does not match its pin' }

# Build beside the destination. Move into place only when the ZIP is complete.
$directory = [IO.Path]::GetDirectoryName($Out)
[void][IO.Directory]::CreateDirectory($directory)
$work = Join-Path $directory ('.source-' + [guid]::NewGuid().ToString('N') + '.partial')
$temp = $work + '.x264'
try {
  # git archive stops when one of the paths matches nothing in the commit.
  & $git -C $root archive --format=zip "--output=$work" $commitId -- @paths
  if ($LASTEXITCODE) { throw 'git archive of the Host sources failed' }
  & $git -C $x264 archive --format=zip "--output=$temp" --prefix=external/pinned-x264-source/ $x264Commit
  if ($LASTEXITCODE) { throw 'git archive of x264 failed' }
  $zip = [IO.Compression.ZipFile]::Open($work, 'Update')
  try {
    # Check the archive itself. A directory pathspec can still match when a build
    # script is missing or excluded by an export-ignore attribute.
    $installerFiles = @('build-native.ps1', 'stage-payload.ps1', 'new-msi.ps1', 'build.ps1',
      'source-archive.ps1', 'host-notices.txt.in', 'host-layout.ps1', 'host-tables.json', 'import-tables.vbs', 'msi-apply.vbs', 'simplify-msi.vbs', 'compact-msi.ps1')
    foreach ($file in $installerFiles) {
      if (-not $zip.GetEntry("tools/host-installer/$file")) { throw "missing installer source in archive: $file" }
    }
    foreach ($file in $operatorScripts) {
      if ([bool]$zip.GetEntry($file) -ne $development) { throw "unexpected source layout in archive: $file" }
    }
    function Put([string]$name, [byte[]]$bytes) { $e = $zip.CreateEntry($name, [IO.Compression.CompressionLevel]::Optimal); $s = $e.Open(); try { $s.Write($bytes, 0, $bytes.Length) } finally { $s.Dispose() } }
    $own = @($zip.Entries | Where-Object { -not $_.FullName.EndsWith('/') }).Count
    $in = [IO.Compression.ZipFile]::OpenRead($temp); $x264Files = 0
    try {
      foreach ($e in $in.Entries) {
        if ($e.FullName.EndsWith('/')) { continue }
        $rs = $e.Open(); $ms = New-Object IO.MemoryStream; try { $rs.CopyTo($ms) } finally { $rs.Dispose() }
        Put $e.FullName $ms.ToArray(); $x264Files++
      }
    } finally { $in.Dispose() }
    Put "external/pinned-opus-source/opus-$opusVersion.tar.gz" ([IO.File]::ReadAllBytes($opus))
    Put "external/pinned-native-display-sdk/$($sdkPin.name)" ([IO.File]::ReadAllBytes($sdk))
    $note = @(
      "Multitap Host $Version - corresponding source",
      '',
      "Multitap files: commit $commitId, the tracked files the Host's programs are built from, unchanged.",
      'Third-party sources, unmodified, as the build takes them:',
      "  external/pinned-x264-source/         x264 commit $x264Commit",
      "  external/pinned-opus-source/         opus-$opusVersion.tar.gz, SHA-256 $opusSha",
      "  external/pinned-native-display-sdk/  $($sdkPin.name), SHA-256 $($sdkPin.sha256)",
      '',
      'Build from a clean Git checkout of the Host sources. The x264 check also requires a clean Git',
      'checkout of the pinned commit. See apps/windows_host/third_party/x264/README.md,',
      'native/third_party/opus/opus.cmake and tools/fetch-libvirtualdisplay.ps1 for the source inputs.',
      'Prepare the pinned drivers with tools/build-virtual-display.ps1, tools/fetch-libvirtualdisplay.ps1,',
      'tools/fetch-usb-drivers.ps1 and tools/fetch-winfsp.ps1. Then run the following in order.',
      '  tools/host-installer/build-native.ps1                       MultitapHost.exe, MultitapHostTool.exe',
      '  flutter pub get --enforce-lockfile                         in apps/windows_client',
      '  tools/build-portable-windows.ps1 -Variant HostSettings      MultitapHostSettings.exe',
      '  tools/release/host-corresponding-source.ps1                source archive for this version',
      '  tools/host-installer/stage-payload.ps1                      Host files and corresponding source',
      '  tools/host-installer/new-msi.ps1                            new MSI and embedded cabinet',
      '  tools/host-installer/build.ps1                              Host installer EXE',
      'Licences: LICENSE (AGPL-3.0) for the Multitap files, each third-party source under its own licence; see the notices beside this archive.', '')
    Put 'SOURCE.txt' ([Text.Encoding]::UTF8.GetBytes(($note -join "`n")))
  } finally { $zip.Dispose() }
  [IO.File]::Move($work, $Out)
} finally { Remove-Item -LiteralPath $temp -ErrorAction SilentlyContinue }
"source zip: commit $commitId, $own tracked files, x264 $x264Files files, opus-$opusVersion.tar.gz, $($sdkPin.name); $((Get-Item -LiteralPath $Out).Length) bytes"
