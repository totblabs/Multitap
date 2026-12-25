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
# Started without a console window, Windows hides the first window a program shows as well: it is shown once more.
Add-Type -Namespace Probe -Name Show -MemberDefinition '[DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr window, int how); [DllImport("user32.dll")] public static extern bool SetWindowPos(IntPtr window, IntPtr after, int x, int y, int w, int h, uint flags);'
$form.Add_Shown({ [void][Probe.Show]::ShowWindow($form.Handle, 4); [void][Probe.Show]::SetWindowPos($form.Handle, [IntPtr](-1), 0, 0, 0, 0, 0x13); [IO.File]::WriteAllText((Join-Path $Out 'ready'), "$($form.Handle)") })
[Windows.Forms.Application]::Run($form)
