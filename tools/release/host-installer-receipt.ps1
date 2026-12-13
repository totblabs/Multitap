# Build receipt (<exe>.json) of an MSI-based Host installer, the same shape as
# the Windows client's: payloadVerified, filename, size, sha256, version,
# product and the payload inventory (path, size, sha256). The GitHub release
# bundle (tools/release/github-release-bundle.mjs) and the image's download
# bundle require it next to every installer.
#
#   tools\release\host-installer-receipt.ps1 -Build .artifacts\host-installer\<ver>-<stamp> -Payload .artifacts\h<NN>-payload
#
# Read-only on the build. By default, it writes <exe>.json next to the installer
# and its .work directory for cabinet verification. Neither can already exist.
# Checks before writing anything:
#   1. the installer's bytes match the build record (build.json exeSha256/exeBytes);
#   2. package.msi matches the build record (packageSha256) and is embedded
#      byte for byte in the installer;
#   3. the MSI tables and embedded cabinet match every payload path, size and SHA-256;
#   4. the payload's multitap-host.json carries the same version.
param(
  [Parameter(Mandatory)][string]$Build,
  [Parameter(Mandatory)][string]$Payload,
  [string]$Out
)
$ErrorActionPreference = 'Stop'
function Get-VerifiedHostPayloadInventory {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][string]$Msi,
        [Parameter(Mandatory)][ValidatePattern('\A[0-9a-fA-F]{64}\z')][string]$ExpectedMsiSha256,
        [Parameter(Mandatory)][string]$Payload,
        [Parameter(Mandatory)][string]$Work
    )
    $ErrorActionPreference = 'Stop'

    function Resolve-ReceiptPath([string]$Path) {
        $full = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Path)
        if ($full -notmatch '\A[A-Za-z]:\\[^:]+\z') { throw 'Expected a local filesystem path' }
        [IO.Path]::GetFullPath($full).TrimEnd('\')
    }

    function Close-ReceiptCom($Object) {
        if ($null -ne $Object) {
            [void][Runtime.InteropServices.Marshal]::ReleaseComObject($Object)
        }
    }

    # Read the current database, never a previous build's layout or cabinet.
    function Read-ReceiptTable([string]$Table, [string[]]$Columns) {
        $names = foreach ($name in $Columns) { '`' + $name + '`' }
        $sql = 'SELECT ' + ($names -join ',') + ' FROM `' + $Table + '`'
        $view = $db.GetType().InvokeMember('OpenView', 'InvokeMethod', $null, $db, @($sql))
        try {
            [void]$view.GetType().InvokeMember('Execute', 'InvokeMethod', $null, $view, $null)
            while ($null -ne ($row = $view.GetType().InvokeMember('Fetch', 'InvokeMethod', $null, $view, $null))) {
                try {
                    $fields = @{}
                    for ($i = 0; $i -lt $Columns.Count; $i++) {
                        $fields[$Columns[$i]] = [string]$row.GetType().InvokeMember(
                            'StringData', 'GetProperty', $null, $row, @(($i + 1)))
                    }
                    $fields
                } finally { Close-ReceiptCom $row }
            }
        } finally {
            try { [void]$view.GetType().InvokeMember('Close', 'InvokeMethod', $null, $view, $null) }
            finally { Close-ReceiptCom $view }
        }
    }

    function Export-ReceiptCabinet([string]$Path) {
        $sql = 'SELECT `Data` FROM `_Streams` WHERE `Name`=''payload.cab'''
        $view = $db.GetType().InvokeMember('OpenView', 'InvokeMethod', $null, $db, @($sql))
        try {
            [void]$view.GetType().InvokeMember('Execute', 'InvokeMethod', $null, $view, $null)
            $row = $view.GetType().InvokeMember('Fetch', 'InvokeMethod', $null, $view, $null)
            if ($null -eq $row) { throw 'Embedded payload.cab missing' }
            try {
                $left = [int]$row.GetType().InvokeMember('DataSize', 'GetProperty', $null, $row, @(1))
                if ($left -lt 36) { throw 'Invalid embedded cabinet size' }
                $output = [IO.File]::Open($Path, 'CreateNew', 'Write', 'None')
                try {
                    $latin1 = [Text.Encoding]::GetEncoding(28591, [Text.EncoderFallback]::ExceptionFallback, [Text.DecoderFallback]::ExceptionFallback)
                    while ($left -gt 0) {
                        $take = [Math]::Min([int]$left, [int]1MB)
                        # In byte mode, automation gives one character per byte,
                        # including NULs. Convert all of them without a code-page fallback.
                        $chunk = $row.GetType().InvokeMember(
                            'ReadStream', 'InvokeMethod,GetProperty', $null, $row, @(1, $take, 1))
                        if ($chunk -isnot [string] -or $chunk.Length -ne $take) { throw 'Invalid embedded stream' }
                        $bytes = $latin1.GetBytes($chunk)
                        if ($bytes.Length -ne $take) { throw 'Short read from embedded cabinet' }
                        $output.Write($bytes, 0, $take)
                        $left -= $take
                    }
                } finally { $output.Dispose() }
            } finally { Close-ReceiptCom $row }
        } finally {
            try { [void]$view.GetType().InvokeMember('Close', 'InvokeMethod', $null, $view, $null) }
            finally { Close-ReceiptCom $view }
        }
    }

    # Validate the actual CAB member names BEFORE expand.exe -F:* sees them.
    # The Host uses only flat 30-byte ASCII File keys, in File.Sequence order.
    function Assert-ReceiptCabinet([string]$Path, $Sequence) {
        $reader = [IO.BinaryReader]::new([IO.File]::OpenRead($Path))
        try {
            $stream = $reader.BaseStream
            if ($reader.ReadUInt32() -ne 0x4643534D) { throw 'Invalid cabinet signature' }
            $stream.Position = 8
            if ($reader.ReadUInt32() -ne $stream.Length) { throw 'Invalid cabinet length' }
            $stream.Position = 16
            $offset = $reader.ReadUInt32()
            $stream.Position = 26
            $folders = $reader.ReadUInt16()
            $count = $reader.ReadUInt16()
            $flags = $reader.ReadUInt16()
            if (!$folders -or $count -ne $Sequence.Count -or ($flags -band 3) -or $offset -lt 36) {
                throw 'Expected one complete embedded Host cabinet'
            }
            $stream.Position = $offset
            for ($i = 1; $i -le $count; $i++) {
                $expected = $Sequence[$i]
                $size = $reader.ReadUInt32()
                [void]$reader.ReadUInt32() # offset within folder
                $folder = $reader.ReadUInt16()
                $stream.Position += 6 # date, time, attributes
                $key = [Text.Encoding]::ASCII.GetString($reader.ReadBytes(30))
                if ($folder -ge $folders -or $size -ne $expected.size -or
                    ![string]::Equals($key, $expected.key, [StringComparison]::Ordinal) -or
                    $reader.ReadByte() -ne 0) {
                    throw "Unexpected cabinet entry at sequence $i"
                }
            }
        } finally { $reader.Dispose() }
    }

    function Get-ReceiptLeaf([string]$Name) {
        $leaf = $Name.Split('|')[-1]
        if (!$leaf -or $leaf -match '[\\/:*?"<>|\x00-\x1f]|[. ]\z') {
            throw 'Invalid MSI target name'
        }
        $leaf
    }

    $Msi = Resolve-ReceiptPath $Msi
    $Payload = Resolve-ReceiptPath $Payload
    $Work = Resolve-ReceiptPath $Work
    if ($Work.StartsWith($Payload + '\', [StringComparison]::OrdinalIgnoreCase) -or
        (Test-Path -LiteralPath $Work) -or ![IO.Directory]::Exists($Payload)) {
        throw 'Expected an existing payload and a separate new work directory'
    }
    if ((Get-FileHash -LiteralPath $Msi -Algorithm SHA256).Hash -ne $ExpectedMsiSha256) {
        throw 'MSI does not match build record'
    }
    [void](New-Item -ItemType Directory -Path $Work)
    $cabinet = [IO.Path]::Combine($Work, 'payload.cab')
    $expanded = [IO.Path]::Combine($Work, 'expanded')
    $installer = New-Object -ComObject WindowsInstaller.Installer
    try {
        $db = $installer.GetType().InvokeMember('OpenDatabase', 'InvokeMethod', $null, $installer, @($Msi, 0)) # read-only
        try {
            $media = @(Read-ReceiptTable 'Media' @('DiskId', 'LastSequence', 'Cabinet'))
            $files = @(Read-ReceiptTable 'File' @('File', 'Component_', 'FileName', 'FileSize', 'Attributes', 'Sequence'))
            if (!$files.Count -or $media.Count -ne 1 -or $media[0].Cabinet -cne '#payload.cab' -or
                $media[0].DiskId -ne '1' -or [int]$media[0].LastSequence -ne $files.Count) {
                throw 'Expected all Host files on a single embedded medium'
            }
            $dirs = [Collections.Generic.Dictionary[string,object]]::new([StringComparer]::Ordinal)
            foreach ($d in (Read-ReceiptTable 'Directory' @('Directory','Directory_Parent','DefaultDir'))) {
                $dirs.Add($d.Directory, $d)
            }
            $components = [Collections.Generic.Dictionary[string,string]]::new([StringComparer]::Ordinal)
            foreach ($c in (Read-ReceiptTable 'Component' @('Component','Directory_'))) {
                $components.Add($c.Component, $c.Directory_)
            }
            Export-ReceiptCabinet $cabinet
        } finally { Close-ReceiptCom $db }
    } finally { Close-ReceiptCom $installer }
    if ((Get-FileHash -LiteralPath $Msi -Algorithm SHA256).Hash -ne $ExpectedMsiSha256) {
        throw 'MSI changed while reading the database'
    }

    if (!$dirs.ContainsKey('HOSTROOT')) { throw 'Missing Host install root' }
    $sequence = [Collections.Generic.Dictionary[int,object]]::new()
    $targets = [Collections.Generic.Dictionary[string,object]]::new([StringComparer]::OrdinalIgnoreCase)
    $keys = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    foreach ($file in $files) {
        $index = [int]$file.Sequence
        if ($index -lt 1 -or $index -gt $files.Count -or $file.File -cnotmatch '\AF_[0-9a-f]{28}\z' -or
            !$keys.Add($file.File) -or ([int]$file.Attributes -band 8192) -or
            !$components.ContainsKey($file.Component_)) {
            throw "Invalid MSI file at sequence $index"
        }
        $relative = Get-ReceiptLeaf $file.FileName
        $id = $components[$file.Component_]
        for ($depth = 0; $id -cne 'HOSTROOT'; $depth++) {
            if (!$id -or !$dirs.ContainsKey($id) -or $depth -ge $dirs.Count) {
                throw "Invalid directory chain at sequence $index"
            }
            # DefaultDir is target[:source]. A virtual '.' adds no path segment.
            $target = $dirs[$id].DefaultDir.Split(':')[0]
            if ($target -ne '.') { $relative = (Get-ReceiptLeaf $target) + '\' + $relative }
            $id = $dirs[$id].Directory_Parent
        }
        $entry = @{ key = $file.File; size = [long]$file.FileSize; path = $relative; index = $index }
        $targets.Add($relative, $entry)
        $sequence.Add($index, $entry)
    }
    Assert-ReceiptCabinet $cabinet $sequence
    [void](New-Item -ItemType Directory -Path $expanded)
    Push-Location -LiteralPath $Work
    try {
        & ([IO.Path]::Combine([Environment]::SystemDirectory, 'expand.exe')) '-F:*' 'payload.cab' 'expanded' | Out-Null
        if ($LASTEXITCODE -ne 0) { throw 'Embedded cabinet expansion failed' }
    } finally { Pop-Location }
    if ([IO.Directory]::GetFileSystemEntries($expanded).Length -ne $files.Count) {
        throw 'Unexpected number of extracted cabinet members'
    }

    # Enumerate real files including hidden entries. Never open a path supplied
    # by an MSI Directory/FileName field. Do not follow junctions or symlinks.
    $verified = [Collections.Generic.List[object]]::new()
    $pending = [Collections.Generic.Stack[IO.DirectoryInfo]]::new()
    $pending.Push([IO.DirectoryInfo]::new($Payload))
    while ($pending.Count) {
        $folder = $pending.Pop()
        if ($folder.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Payload directory is a link' }
        foreach ($item in $folder.GetFileSystemInfos()) {
            if ($item.Attributes -band [IO.FileAttributes]::ReparsePoint) { throw 'Payload contains a link' }
            if ($item -is [IO.DirectoryInfo]) { $pending.Push($item); continue }
            $relative = $item.FullName.Substring($Payload.Length + 1)
            if (!$targets.ContainsKey($relative)) { throw 'Unexpected payload file or duplicate target' }
            $entry = $targets[$relative]
            [void]$targets.Remove($relative)
            $member = [IO.FileInfo]::new([IO.Path]::Combine($expanded, $entry.key))
            if (!$member.Exists -or ($member.Attributes -band [IO.FileAttributes]::ReparsePoint) -or
                $item.Length -ne $entry.size -or $member.Length -ne $entry.size) {
                throw "Missing member or size mismatch at sequence $($entry.index)"
            }
            $actual = (Get-FileHash -LiteralPath $member.FullName -Algorithm SHA256).Hash
            if ($actual -ne (Get-FileHash -LiteralPath $item.FullName -Algorithm SHA256).Hash) {
                throw "Payload SHA-256 mismatch at sequence $($entry.index)"
            }
            $verified.Add([ordered]@{
                path = $entry.path.Replace('\','/'); sha256 = $actual.ToLowerInvariant(); size = $entry.size
            })
        }
    }
    if ($targets.Count -ne 0) { throw 'Payload is missing MSI files' }
    # Emit only the verified cabinet digests, only after every file matched.
    $verified | Sort-Object -Property { $_.path }
}

$Build = (Resolve-Path -LiteralPath $Build).Path; $Payload = (Resolve-Path -LiteralPath $Payload).Path
$record = Get-Content -Raw -Encoding UTF8 (Join-Path $Build 'build.json') | ConvertFrom-Json
$version = [string]$record.version
if ($version -notmatch '^\d+\.\d+\.\d+$') { throw "build.json version is not x.y.z: $version" }
$exeName = "Multitap-Host-$version-windows-x64.exe"
$exe = Join-Path $Build $exeName; $msi = Join-Path $Build 'package.msi'
if (-not $Out) { $Out = "$exe.json" }
$Out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Out)
if (Test-Path -LiteralPath $Out) { throw "receipt already exists, not overwritten: $Out" }
function Sha([string]$path) { (Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant() }

# 1. Installer = build record.
$exeInfo = Get-Item -LiteralPath $exe; $exeSha = Sha $exe
if ($exeInfo.Length -ne [int64]$record.exeBytes -or $exeSha -ne ([string]$record.exeSha256).ToLowerInvariant()) { throw "$exeName does not match build.json" }

# 2. package.msi = build record, embedded in the installer.
if ((Sha $msi) -ne ([string]$record.packageSha256).ToLowerInvariant()) { throw 'package.msi does not match build.json packageSha256' }
$latin = [Text.Encoding]::GetEncoding(28591)
$exeText = $latin.GetString([IO.File]::ReadAllBytes($exe)); $msiText = $latin.GetString([IO.File]::ReadAllBytes($msi))
$head = $msiText.Substring(0, [Math]::Min(65536, $msiText.Length)); $at = $exeText.IndexOf($head, [StringComparison]::Ordinal)
if ($at -lt 0 -or $at + $msiText.Length -gt $exeText.Length -or -not [string]::Equals($exeText.Substring($at, $msiText.Length), $msiText, [StringComparison]::Ordinal)) { throw 'package.msi is not embedded byte for byte in the installer' }
if ($exeText.IndexOf($head, $at + 1, [StringComparison]::Ordinal) -ge 0) { throw 'package.msi start appears twice in the installer' }
Remove-Variable exeText, msiText, head

# 3. Check every file against its exact install path and the embedded bytes.
$work = $Out + '.work'
$inventory = @(Get-VerifiedHostPayloadInventory -Msi $msi -ExpectedMsiSha256 $record.packageSha256 -Payload $Payload -Work $work)

# 4. Payload version.
$manifest = Get-Content -Raw -Encoding UTF8 (Join-Path $Payload 'multitap-host.json') | ConvertFrom-Json
if ([string]$manifest.version -ne $version) { throw "payload multitap-host.json is $($manifest.version), installer is $version" }

$receipt = [ordered]@{ payloadVerified = $true; product = 'host'; filename = $exeName; size = $exeInfo.Length; version = $version; sha256 = $exeSha; files = @($inventory) }
$json = $receipt | ConvertTo-Json -Depth 5
$stream = [IO.File]::Open($Out, [IO.FileMode]::CreateNew)
try { $bytes = [Text.UTF8Encoding]::new($false).GetBytes($json + "`n"); $stream.Write($bytes, 0, $bytes.Length) } finally { $stream.Dispose() }
"receipt: $Out ($($inventory.Count) files)"
