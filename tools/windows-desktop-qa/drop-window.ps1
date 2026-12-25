# A program's window for drops.ps1. It takes files as many programs do, by their names (CF_HDROP): only while they are
# told to it can they be read, so it copies them to -Out at once. -Refuses: a window that takes nothing.
param([Parameter(Mandatory)][string]$Out, [int]$X, [int]$Y, [int]$Width, [int]$Height, [switch]$Refuses)
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
$form = New-Object Windows.Forms.Form; $form.Text = 'Probe program'; $form.StartPosition = 'Manual'; $form.TopMost = $true
$form.Bounds = New-Object Drawing.Rectangle $X, $Y, $Width, $Height; $form.AllowDrop = -not $Refuses
$form.Add_DragEnter({ $_.Effect = if ($_.Data.GetDataPresent([Windows.Forms.DataFormats]::FileDrop)) { [Windows.Forms.DragDropEffects]::Copy } else { [Windows.Forms.DragDropEffects]::None } })
$form.Add_DragDrop({
  $names = @($_.Data.GetData([Windows.Forms.DataFormats]::FileDrop)); foreach ($name in $names) { Copy-Item -LiteralPath $name -Destination $Out -Recurse }
  [IO.File]::WriteAllText((Join-Path $Out 'done'), "$($names.Count) file(s)")
})
$form.Add_Shown({ [IO.File]::WriteAllText((Join-Path $Out 'ready'), 'ready') })
[Windows.Forms.Application]::Run($form)
