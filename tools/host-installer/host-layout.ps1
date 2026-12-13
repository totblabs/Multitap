# Stable identity for the installed Host and the MSI Upgrade table.
function Get-HostProductCode {
    param([Parameter(Mandatory)][ValidatePattern('^\d+\.\d+\.\d+$')][string]$Version)
    # UUIDv5 in the Host family's namespace. GUID byte order differs from UUID.
    $bytes = ([guid]'2E30742F-D372-57A6-B6C2-26D3AC872973').ToByteArray()
    [Array]::Reverse($bytes, 0, 4)
    [Array]::Reverse($bytes, 4, 2)
    [Array]::Reverse($bytes, 6, 2)
    $sha = [Security.Cryptography.SHA1]::Create()
    try { $hash = $sha.ComputeHash([byte[]]($bytes + [Text.Encoding]::UTF8.GetBytes("Product/$Version/x64"))) }
    finally { $sha.Dispose() }
    $id = $hash[0..15]
    $id[6] = ($id[6] -band 15) -bor 80
    $id[8] = ($id[8] -band 63) -bor 128
    [Array]::Reverse($id, 0, 4)
    [Array]::Reverse($id, 4, 2)
    [Array]::Reverse($id, 6, 2)
    '{' + ([guid][byte[]]$id).ToString().ToUpperInvariant() + '}'
}

# Create the table sources for Windows Installer from the complete new payload.
# The keys, component GUIDs, short names, registry and service semantics belong
# to the product family. File sizes and PE versions belong to this build.
function Write-HostInstallerTables {
    param(
        [Parameter(Mandatory)][string]$Layout,
        [Parameter(Mandatory)][string]$Version,
        [Parameter(Mandatory)][string]$ProductCode,
        [Parameter(Mandatory)][string]$Payload,
        [Parameter(Mandatory)][string]$Work
    )
    $schema = Get-Content -LiteralPath $Layout -Raw -Encoding UTF8 | ConvertFrom-Json
    $enc = [Text.Encoding]::GetEncoding(949, [Text.EncoderFallback]::ExceptionFallback, [Text.DecoderFallback]::ExceptionFallback)
    $nl = [Environment]::NewLine
    $tab = [string][char]9
    $dir = @{}
    foreach ($row in ($schema.Directory | Select-Object -Skip 3)) {
        $dir.Add($row[0], @{ parent = $row[1]; leaf = $row[2].Split('|')[-1] })
    }
    $byComponent = @{}
    foreach ($row in ($schema.Component | Select-Object -Skip 3)) {
        $byComponent.Add($row[0], $row[2])
    }

    # Read the stage's digest list without using its paths as file inputs.
    $hashes = @{}
    foreach ($line in [IO.File]::ReadAllLines("$Payload.sha256")) {
        if ($line -cnotmatch '^([0-9a-f]{64})  (.+)$') { throw 'Invalid staged digest' }
        $hashes.Add($Matches[2], $Matches[1])
    }
    if ($hashes.Count -ne 93) { throw 'Incomplete staged digest list' }
    $manifest = @{}
    $sequence = @{}
    $files = Join-Path $Work 'files'
    New-Item -ItemType Directory -Path $files | Out-Null
    foreach ($row in ($schema.File | Select-Object -Skip 3)) {
        $key = $row[0]
        if ($key -cnotmatch '^F_[a-f0-9]{28}$') { throw "Invalid cabinet name: $key" }
        $path = $row[2].Split('|')[-1].Replace('{version}', $Version)
        $id = $byComponent[$row[1]]
        for ($depth = 0; $id -ne 'HOSTROOT'; $depth++) {
            if (!$id -or !$dir.ContainsKey($id) -or $depth -ge $dir.Count) { throw "Invalid directory chain for $key" }
            if ($dir[$id].leaf -ne '.') { $path = $dir[$id].leaf + '\' + $path }
            $id = $dir[$id].parent
        }
        if ($path -match '(^|\\)\.{0,2}(\\|$)|[:/\x00-\x1f]') { throw "Invalid payload name for $key" }
        $manifest.Add($path, $key)
        $sequence.Add([int]$row[7], $key)
        $inputFile = Get-Item -LiteralPath (Join-Path $Payload $path) -Force
        if ($inputFile.PSIsContainer -or $inputFile.Length -gt [int]::MaxValue) { throw "Invalid input: $path" }
        $target = Join-Path $files $key
        [IO.File]::Copy($inputFile.FullName, $target, $false)
        if ((Get-FileHash -LiteralPath $target -Algorithm SHA256).Hash -ne $hashes[$path.Replace('\','/')]) {
            throw "Payload changed after staging: $path"
        }
        $row[3] = [string](Get-Item -LiteralPath $target).Length
        if ($row[4] -eq '{fileVersion}') {
            $v = [Diagnostics.FileVersionInfo]::GetVersionInfo($target)
            if (!$v.FileVersion) { throw "Missing file version: $path" }
            $row[4] = "$($v.FileMajorPart).$($v.FileMinorPart).$($v.FileBuildPart).$($v.FilePrivatePart)"
        }
    }
    $actual = @(Get-ChildItem -LiteralPath $Payload -File -Recurse -Force)
    if ($actual.Count -ne $manifest.Count -or $actual.Count -ne 93) { throw 'Unexpected payload file count' }
    foreach ($item in $actual) {
        if (!$manifest.ContainsKey($item.FullName.Substring($Payload.Length + 1))) { throw "Extra file: $($item.Name)" }
    }
    foreach ($p in $schema.PSObject.Properties) {
        if ($p.Name -notmatch '^[a-z_]+$') { throw 'Invalid table name' }
        $lines = foreach ($row in $p.Value) {
            $s = ($row -join $tab).Replace('{version}', $Version).Replace('{productCode}', $ProductCode)
            if ($s -match '\{(fileVersion|size)\}|[\r\n]') { throw "Invalid row in $($p.Name)" }
            $s
        }
        [IO.File]::WriteAllLines((Join-Path $Work ($p.Name + '.idt')), [string[]]$lines, $enc)
    }
    [IO.File]::WriteAllText((Join-Path $Work 'codepage.idt'), $nl + $nl + '949' + $tab + '_ForceCodepage' + $nl, $enc)
    for ($i = 1; $i -le $sequence.Count; $i++) {
        if (!$sequence.ContainsKey($i)) { throw "Missing cabinet sequence $i" }
        $sequence[$i]
    }
}

# The staging and authoring steps agree on the exact UTF-8 file the native
# removal code will read. This also excludes duplicate keys and hidden NULs.
function Get-HostIdentityJson {
    param([string]$Version, [guid]$ProductCode)
    [ordered]@{
        product = 'MultitapHost'
        version = $Version
        service = 'MultitapHost'
        installer = 'WindowsInstaller'
        productCode = $ProductCode.ToString('B').ToUpperInvariant()
        upgradeCode = '{2E30742F-D372-57A6-B6C2-26D3AC872973}'
    } | ConvertTo-Json -Compress
}

# The service and its console tool share all version fields. Check their PE
# subsystems too so that swapping the two programs cannot pass unnoticed.
function Assert-HostProgramKind([IO.FileInfo]$File, [string]$Name) {
  $reader = [IO.BinaryReader]::new($file.OpenRead())
  try {
    if ($reader.ReadUInt16() -ne 0x5a4d) { throw "Invalid executable: $Name" }
    $reader.BaseStream.Position = 60
    $reader.BaseStream.Position = $reader.ReadUInt32()
    if ($reader.ReadUInt32() -ne 0x4550 -or $reader.ReadUInt16() -ne 0x8664) { throw "Expected x64 image: $Name" }
    $reader.BaseStream.Position += 16
    if (($reader.ReadUInt16() -band 0x2000) -ne 0 -or $reader.ReadUInt16() -ne 0x20b) { throw "Expected PE32+ executable: $Name" }
    $reader.BaseStream.Position += 66
    $subsystem = $reader.ReadUInt16()
    $expected = if ($Name -in 'MultitapHostTool.exe','MultitapDisplay.exe') { 3 } else { 2 }
    if ($subsystem -ne $expected) { throw "Unexpected PE subsystem: $Name" }
  } finally { $reader.Dispose() }
}
