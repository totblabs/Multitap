$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$projectRoot = Split-Path -Parent $PSScriptRoot
# 3.50 is not for this app: its ANGLE ends a process with several engines (the app has one for each desktop window) in
# an access violation, https://github.com/flutter/flutter/issues/197347. The stable version with the fix of issue 197238 is.
$sdkVersion = '3.47.9'
$expectedSha256 = 'd8e2b5977e09082c6440f89dc1aa887b94c8fbcc3b39222797046295a3f68a9e'
$archiveName = "flutter_windows_$sdkVersion-stable.zip"
$archivePath = Join-Path $projectRoot ".tools/downloads/$archiveName"
$sdkPath = Join-Path $projectRoot '.tools/flutter'

if (Test-Path -LiteralPath (Join-Path $sdkPath 'bin/flutter.bat')) {
    $versionFile = Join-Path $sdkPath 'bin/cache/flutter.version.json'
    $present = if (Test-Path -LiteralPath $versionFile) { (Get-Content -LiteralPath $versionFile -Raw | ConvertFrom-Json).frameworkVersion } else { 'of an unknown version' }
    if ($present -ne $sdkVersion) { throw "$sdkPath is Flutter $present, but Multitap is built with $sdkVersion. Move that folder away and run this script again." }
    Write-Output "Flutter $present already exists at $sdkPath"
    exit 0
}

New-Item -ItemType Directory -Force -Path (Split-Path -Parent $archivePath) | Out-Null
if (-not (Test-Path -LiteralPath $archivePath)) {
    & curl.exe --fail --location --output $archivePath "https://storage.googleapis.com/flutter_infra_release/releases/stable/windows/$archiveName"
    if ($LASTEXITCODE -ne 0) { throw 'Flutter SDK download failed.' }
}
if ((Get-FileHash -LiteralPath $archivePath -Algorithm SHA256).Hash.ToLowerInvariant() -ne $expectedSha256) {
    throw "SHA-256 mismatch: $archivePath"
}

$sevenZip = Join-Path $projectRoot '.tools/7zip/7z.exe'
if (Test-Path -LiteralPath $sevenZip) {
    & $sevenZip x $archivePath "-o$(Join-Path $projectRoot '.tools')" -y -bso0 -bsp0
    if ($LASTEXITCODE -ne 0) { throw 'Flutter SDK extraction failed.' }
} else {
    Expand-Archive -LiteralPath $archivePath -DestinationPath (Join-Path $projectRoot '.tools')
}
Write-Output "Flutter $sdkVersion ready at $sdkPath"
Write-Output 'Run flutter.cmd doctor -v to check Windows C++ build prerequisites.'
