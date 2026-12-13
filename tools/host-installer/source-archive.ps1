# Offline consistency check for host-corresponding-source.ps1. It reads only
# the two version records. Pin, provenance and licence checks remain with the
# producer. No ZIP path is used as a filesystem path.
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem

function Get-HostSourceArchiveIssue($Archive, [string]$Version) {
  $required = @(
    'SOURCE.txt', 'LICENSE', 'apps/windows_host/CMakeLists.txt',
    'apps/windows_host/installer/host_installer.cpp',
    'apps/windows_host/installer/host_installer.manifest',
    'apps/windows_host/installer/host_installer.rc',
    'apps/windows_host/installer/host_installer_text.hpp',
    'apps/windows_host/resources/host.ico', 'apps/windows_host/resources/host_setup.ico',
    'tools/release/host-corresponding-source.ps1',
    'tools/build-portable-windows.ps1', 'tools/build-virtual-display.ps1',
    'tools/copy-vc-runtime.ps1', 'tools/set-executable-icon.ps1',
    'tools/set-executable-manifest-level.ps1', 'tools/windows-executable-policy.ps1'
  )
  foreach ($name in 'build-native.ps1','stage-payload.ps1','source-archive.ps1','host-notices.txt.in',
      'new-msi.ps1','host-layout.ps1','host-tables.json','import-tables.vbs','msi-apply.vbs',
      'build.ps1','simplify-msi.vbs','compact-msi.ps1') {
    $required += "tools/host-installer/$name"
  }
  $entries = @{}
  foreach ($entry in $Archive.Entries) {
    $name = $entry.FullName
    if ($name -match '(^/|[:\\]|//|[. ](/|$))' -or $entries.ContainsKey($name)) {
      return 'ambiguous ZIP entry'
    }
    $entries[$name] = $entry
  }
  foreach ($name in $required) {
    $entry = $entries[$name]
    if (-not $entry -or $entry.Length -eq 0 -or $entry.FullName -cne $name) {
      return 'missing or empty installer source'
    }
  }

  function Read-HostVersionRecord($Entry, [int]$Limit) {
    if ($Entry.Length -gt $Limit) { throw 'Record exceeds limit.' }
    $reader = [IO.StreamReader]::new($Entry.Open(), [Text.UTF8Encoding]::new($false, $true))
    try {
      $buffer = [char[]]::new($Limit + 1)
      $count = $reader.ReadBlock($buffer, 0, $buffer.Length)
      if ($count -gt $Limit) { throw 'Record exceeds limit.' }
      return [string]::new($buffer, 0, $count)
    } finally { $reader.Dispose() }
  }

  $note = Read-HostVersionRecord $entries['SOURCE.txt'] 64KB
  if (($note -split '\r?\n', 2)[0] -cne "Multitap Host $Version - corresponding source") {
    return 'wrong source version'
  }
  $cmake = Read-HostVersionRecord $entries['apps/windows_host/CMakeLists.txt'] 1MB
  $projects = [regex]::Matches($cmake, '(?im)^[ \t]*project[ \t]*\([^\r\n]*')
  $expected = '^[ \t]*project[ \t]*\([ \t]*MultitapHost[ \t]+VERSION[ \t]+' + [regex]::Escape($Version) + '(?=[ \t)])'
  if ($projects.Count -ne 1 -or $projects[0].Value -cnotmatch $expected) { return 'wrong Host project version' }
  return ''
}

function Assert-HostSourceArchive {
  param(
    [Parameter(Mandatory)][string]$Path,
    [Parameter(Mandatory)][ValidatePattern('^[0-9]{1,5}\.[0-9]{1,5}\.[0-9]{1,5}$')][string]$Version
  )
  try {
    $zip = [IO.Compression.ZipFile]::OpenRead((Resolve-Path -LiteralPath $Path -ErrorAction Stop).ProviderPath)
    try { $issue = Get-HostSourceArchiveIssue $zip $Version }
    finally { $zip.Dispose() }
  } catch { throw 'Cannot read Host source archive.' }
  if ($issue) { throw "Invalid Host source archive: $issue." }
}
