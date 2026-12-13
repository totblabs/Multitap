param(
  [Parameter(Mandatory)][string]$OutputFile,
  [ValidateRange(1,1441)][int]$Samples=1441,
  [ValidateRange(1,3600)][int]$IntervalSeconds=60
)
$ErrorActionPreference='Stop'
$utf8=[Text.UTF8Encoding]::new($false)
$file=[IO.File]::Open($OutputFile, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::Read)
$watch=[Diagnostics.Stopwatch]::StartNew()
try {
  $writer=[IO.StreamWriter]::new($file,$utf8)
  $writer.AutoFlush=$true
  for ($index=0; $index -lt $Samples; ++$index) {
    $due=$index * $IntervalSeconds
    $wait=$due-$watch.Elapsed.TotalSeconds
    if ($wait -gt 0) { Start-Sleep -Milliseconds ([Math]::Ceiling(1000*$wait)) }
    $at=$watch.Elapsed.TotalSeconds
    $row=[ordered]@{sample=$index; seconds=[Math]::Round($at,3); utc=[DateTime]::UtcNow.ToString('o'); processes=@()}
    if ($at-$due -ge $IntervalSeconds) {
      $row.error='missed_interval'
      $index=[Math]::Min($Samples-1, [Math]::Floor($at/$IntervalSeconds))
    } else {
      try {
        $service=Get-CimInstance Win32_Service -Filter "Name='MultitapHost'" -Property ProcessId,State
        $row.service=$service.State
        $processes=Get-CimInstance Win32_Process -Filter "Name='MultitapHost.exe' OR Name='Multitap.exe'" -Property Name,ProcessId,CreationDate,PrivatePageCount,ThreadCount,HandleCount,KernelModeTime,UserModeTime
        $row.processes=@(foreach($proc in $processes) {
          $role=if($proc.Name -eq 'Multitap.exe'){'client'}elseif($proc.ProcessId -eq $service.ProcessId){'service'}else{'host-child'}
          [ordered]@{role=$role;pid=$proc.ProcessId;started=$proc.CreationDate.ToUniversalTime().ToString('o');privateBytes=[int64]$proc.PrivatePageCount;handles=[int]$proc.HandleCount;threads=[int]$proc.ThreadCount;cpu100ns=([int64]$proc.KernelModeTime+[int64]$proc.UserModeTime)}
        })
      } catch { $row.error='sample_failed' }
    }
    $writer.WriteLine((ConvertTo-Json -InputObject $row -Depth 5 -Compress))
  }
} finally {
  if ($writer) { $writer.Dispose() }
  $file.Dispose()
}
