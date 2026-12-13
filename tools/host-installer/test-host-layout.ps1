# Reject malformed identity before inspecting programs or writing a package.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Work)
$ErrorActionPreference = 'Stop'
. "$PSScriptRoot\host-layout.ps1"
if (Test-Path -LiteralPath $Work) { throw 'Use an unused directory' }
[void](New-Item -ItemType Directory -Path $Work)
$Work = (Resolve-Path -LiteralPath $Work).Path
$version = '1.1.79'
$product = Get-HostProductCode $version
if ($product -cne '{767686D5-F927-5C11-8C47-369A0E6F81F4}') { throw 'Product identity changed' }
$valid = [ordered]@{
  product = 'MultitapHost'
  version = $version
  service = 'MultitapHost'
  installer = 'WindowsInstaller'
  productCode = $product
  upgradeCode = '{2E30742F-D372-57A6-B6C2-26D3AC872973}'
} | ConvertTo-Json -Compress
if (![string]::Equals($valid, (Get-HostIdentityJson $version $product), [StringComparison]::Ordinal)) { throw 'Unexpected canonical marker' }
$cases = [ordered]@{
  'lowercase GUID' = $valid.Replace($product, $product.ToLowerInvariant())
  'different property name' = $valid.Replace('productCode','ProductCode')
  'oversize marker' = $valid.PadRight(8193)
  'wrong version' = $valid.Replace($version, '1.1.80')
  'list instead of GUID' = $valid.Replace(('"' + $product + '"'), ('["' + $product + '"]'))
  'duplicate key' = $valid.Insert(1, '"product":"Other",')
  'escaped NUL' = $valid.Replace('MultitapHost', 'Multitap\u0000Host')
  'UTF16 encoding' = $valid
  'wrong service' = $valid.Replace('"service":"MultitapHost"', '"service":"Other"')
}
$missed = 0
foreach ($item in $cases.GetEnumerator()) {
  $encoding = [Text.UTF8Encoding]::new($false)
  if ($item.Key -eq 'UTF16 encoding') { $encoding = [Text.Encoding]::Unicode }
  elseif ($item.Value -ceq $valid) { throw 'Fixture did not alter the marker' }
  [IO.File]::WriteAllText((Join-Path $Work 'multitap-host.json'), $item.Value, $encoding)
  $failure = $null
  try {
    & "$PSScriptRoot\new-msi.ps1" -Version $version -Payload $Work -Out (Join-Path (Split-Path $Work -Parent) ((Split-Path $Work -Leaf) + '.msi'))
  } catch { $failure = $_.Exception.Message }
  if ($failure -ne 'Payload identity and installer do not match') {
    "FAIL $($item.Key)"
    $missed++
  } else {
    "PASS $($item.Key)"
  }
}
if ($missed) { throw "Missed marker cases: $missed" }
