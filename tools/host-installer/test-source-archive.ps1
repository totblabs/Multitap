# Windows PowerShell 5.1. All fixture archives live in memory.
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'source-archive.ps1')

function Assert-SourceFixture([string]$Case, [string]$Expected = '') {
  $title = 'Multitap Host 1.2.3 - corresponding source'
  $project = 'project(MultitapHost VERSION 1.2.3 LANGUAGES CXX)'
  $files = @{
    'SOURCE.txt' = $title + [Environment]::NewLine + 'Additional lines.'
    'LICENSE' = 'fixture'
    'apps/windows_host/CMakeLists.txt' = 'cmake_minimum_required(VERSION 3.20)' + [Environment]::NewLine + $project
    'tools/release/host-corresponding-source.ps1' = 'fixture'
  }
  foreach ($name in 'host_installer.cpp','host_installer.manifest','host_installer.rc','host_installer_text.hpp') {
    $files["apps/windows_host/installer/$name"] = 'fixture'
  }
  foreach ($name in 'host.ico','host_setup.ico') { $files["apps/windows_host/resources/$name"] = 'fixture' }
  foreach ($name in 'build-portable-windows','build-virtual-display','copy-vc-runtime','set-executable-icon',
      'set-executable-manifest-level','windows-executable-policy') { $files["tools/$name.ps1"] = 'fixture' }
  foreach ($name in 'build.ps1','build-native.ps1','new-msi.ps1','host-layout.ps1','host-tables.json',
      'source-archive.ps1','host-notices.txt.in','stage-payload.ps1','msi-apply.vbs','import-tables.vbs',
      'simplify-msi.vbs','compact-msi.ps1') { $files["tools/host-installer/$name"] = 'fixture' }
  $cmake = 'apps/windows_host/CMakeLists.txt'
  $tables = 'tools/host-installer/host-tables.json'
  $duplicate = $null
  switch ($Case) {
    'old title' { $files['SOURCE.txt'] = $title.Replace('1.2.3', '1.2.2') }
    'title below first line' { $files['SOURCE.txt'] = 'Other' + [Environment]::NewLine + $title }
    'wrong CMake' { $files[$cmake] = $project.Replace('1.2.3', '1.2.30') }
    'commented project' { $files[$cmake] = "# $project" }
    'multiple projects' { $files[$cmake] += [Environment]::NewLine + $project }
    'no notice' { $files.Remove('tools/host-installer/host-notices.txt.in') }
    'no table' { $files.Remove($tables) }
    'empty installer' { $files['apps/windows_host/installer/host_installer.cpp'] = '' }
    'duplicate title' { $duplicate = 'SOURCE.txt' }
    'duplicate CMake' { $duplicate = $cmake }
    'duplicate table' { $duplicate = $tables }
    'case alias' { $duplicate = $tables.ToUpperInvariant() }
  }

  $memory = [IO.MemoryStream]::new()
  try {
    $output = [IO.Compression.ZipArchive]::new($memory, [IO.Compression.ZipArchiveMode]::Create, $true)
    try {
      $names = @($files.Keys)
      if ($duplicate) { $names += $duplicate }
      foreach ($name in $names) {
        $stream = $output.CreateEntry($name).Open()
        try {
          $bytes = [Text.Encoding]::UTF8.GetBytes($files[$name])
          $stream.Write($bytes, 0, $bytes.Length)
        } finally { $stream.Dispose() }
      }
    } finally { $output.Dispose() }
    $memory.Position = 0
    $inputZip = [IO.Compression.ZipArchive]::new($memory, [IO.Compression.ZipArchiveMode]::Read)
    try { $issue = Get-HostSourceArchiveIssue $inputZip '1.2.3' }
    finally { $inputZip.Dispose() }
    if ([string]$issue -cne $Expected) { throw "Host source archive regression: $Case ($issue)" }
  } finally { $memory.Dispose() }
}

Assert-SourceFixture 'current'
foreach ($case in 'old title','title below first line') { Assert-SourceFixture $case 'wrong source version' }
foreach ($case in 'wrong CMake','commented project','multiple projects') { Assert-SourceFixture $case 'wrong Host project version' }
foreach ($case in 'no notice','no table','empty installer') { Assert-SourceFixture $case 'missing or empty installer source' }
foreach ($case in 'duplicate title','duplicate CMake','duplicate table','case alias') { Assert-SourceFixture $case 'ambiguous ZIP entry' }
Write-Output 'PASS 13 Host source archive checks'
