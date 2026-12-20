$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$projectRoot = Split-Path -Parent $PSScriptRoot
$sdkVersion = '3.50.3'
$expectedSha256 = '83e0f5179acbef95a2f01db609753820296834fb7b4e15907a425726fb9963b3'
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
