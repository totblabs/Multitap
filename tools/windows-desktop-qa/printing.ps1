# Printing on the desktop for the PC (run.ps1 -App ... -Devices printing): a document printed on the desktop's own
# Multitap printer arrives in the real app as a PDF, and a person saves or cancels it there. Every page of a document
# says its number, so a saved PDF can be counted.
$saved = 'C:\probe printed'; $script:queue = $null; $script:first = $null
Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System; using System.Drawing; using System.Drawing.Imaging; using System.Drawing.Printing; using System.IO; using System.Runtime.InteropServices; using System.Text; using System.Text.RegularExpressions;
public static class ProbePrint {
  // Pages with their number and, for a document with a lot of data, a picture of noise (side x side pixels).
  public static void Print(string printer, string title, int pages, int side) {
    var doc = new PrintDocument(); doc.DocumentName = title; doc.PrinterSettings.PrinterName = printer; doc.PrintController = new StandardPrintController(); int page = 0;
    if (!doc.PrinterSettings.IsValid) throw new Exception("no printer " + printer);
    doc.PrintPage += (s, e) => { page++;
      using (var font = new Font("Arial", 40)) e.Graphics.DrawString(title + ": page " + page + " of " + pages, font, Brushes.Black, 60, 60);
      if (side > 0) using (var noise = Noise(side, page)) e.Graphics.DrawImage(noise, new Rectangle(60, 200, 600, 600)); e.HasMorePages = page < pages; };
    doc.Print();
  }
  static Bitmap Noise(int side, int seed) {
    var image = new Bitmap(side, side, PixelFormat.Format24bppRgb); var data = image.LockBits(new Rectangle(0, 0, side, side), ImageLockMode.WriteOnly, image.PixelFormat);
    var bytes = new byte[data.Stride * side]; new Random(seed).NextBytes(bytes); Marshal.Copy(bytes, 0, data.Scan0, bytes.Length); image.UnlockBits(data); return image;
  }
  // A whole PDF: its beginning, its end and how many pages it holds.
  public static string Look(string path) {
    var bytes = File.ReadAllBytes(path); var text = Encoding.GetEncoding(28591).GetString(bytes);
    if (!text.StartsWith("%PDF-") || text.LastIndexOf("%%EOF") < text.Length - 64) throw new Exception(path + " is no whole PDF (" + bytes.Length + " bytes)");
    return Regex.Matches(text, @"/Type\s*/Page[^s]").Count + " pages, " + (bytes.Length + 1023) / 1024 + " KB";
  }
}
'@
function Our-Queue { Get-CimInstance Win32_Printer | Where-Object { $_.Name -like 'Multitap*' } | Select-Object -First 1 }
function Usual-Printer { "$((Get-CimInstance Win32_Printer -Filter 'Default=TRUE').Name)" }
function Wait-Queue([int]$seconds) { $at = Get-Date; $script:queue = (Wait-For 'the Multitap printer' $seconds { Our-Queue }).Name; $null = Wait-For 'it to be the usual printer' $seconds { (Usual-Printer) -eq $script:queue }; [int]((Get-Date) - $at).TotalMilliseconds }
# "Save as PDF" and Windows' own window for the file's name.
function Save-Document([string]$name) {
  $file = Join-Path $saved $name; $null = Click-Words $apps '^Save as PDF$' 15; $null = Wait-For 'the window for the file name' 15 { Find-Words $apps '^Save$' }; Start-Sleep 1
  [Probe.Keys]::Press(65, 17); [Probe.Keys]::Type($file); Start-Sleep -Milliseconds 500; Save-Screen "printed-$name"; [Probe.Keys]::Press(13, 0)
  $null = Wait-For "$file" 30 { (Test-Path $file) -and (Get-Item $file).Length -gt 0 }; $title = [IO.Path]::GetFileNameWithoutExtension($name); $null = Wait-For "the end of the question about $title" 30 { -not (Find-Words $apps "(?m)^$title\r?$") }; [ProbePrint]::Look($file)
}
# The document in the app, from the moment it was printed. The desktop's queue is empty by then.
function Print-It([string]$title, [int]$pages, [int]$side, [int]$seconds) {
  $at = Get-Date; [ProbePrint]::Print($script:queue, $title, $pages, $side); $printed = [int]((Get-Date) - $at).TotalMilliseconds
  $null = Wait-For "`"$title`" in the app" $seconds { (Find-Words $apps "(?m)^$title\r?$") -and (Find-Words $apps '^Save as PDF$') }; [ordered]@{ printedMs = $printed; inAppMs = [int]((Get-Date) - $at).TotalMilliseconds; left = @(Get-PrintJob -PrinterName $script:queue).Count }
}

if (Test-Path $saved) { Remove-Item $saved -Recurse -Force }; $null = New-Item -ItemType Directory $saved
App-Step 'printConnect' { if (Our-Queue) { throw 'a Multitap printer without a connection' }; $script:first = Usual-Printer; Open-Desktop } -Needed
App-Step 'printerAppears' { $ms = Wait-Queue 30; [ordered]@{ ms = $ms; name = $script:queue; before = $script:first; others = @(Get-CimInstance Win32_Printer | Where-Object { $_.Name -ne $script:queue } | ForEach-Object Name) } } -Needed
App-Step 'printSmall' { $v = Print-It 'small' 3 0 60; $v.pdf = Save-Document 'small.pdf'; if ($v.pdf -notlike '3 pages*') { throw "another document: $($v.pdf)" }; $v }
App-Step 'printBig' { $v = Print-It 'big' 8 2400 180; $v.pdf = Save-Document 'big.pdf'; if ($v.pdf -notlike '8 pages*') { throw "another document: $($v.pdf)" }; $v }
# Three at once: one question after the other, in the order they were printed.
App-Step 'printThree' {
  foreach ($n in 1, 2, 4) { [ProbePrint]::Print($script:queue, "row$n", $n, 0) }
  $null = Wait-For 'the first question' 60 { Find-Words $apps '(?m)^row1\r?$' }; $said = [ordered]@{ first = Save-Document 'row1.pdf' }
  $null = Wait-For 'the second question' 30 { Find-Words $apps '(?m)^row2\r?$' }; Start-Sleep 1; $null = Click-Words $apps '^Cancel$' 10
  $null = Wait-For 'the third question' 30 { Find-Words $apps '(?m)^row4\r?$' }; $said.third = Save-Document 'row4.pdf'
  if ($said.first -notlike '1 pages*' -or $said.third -notlike '4 pages*') { throw "other documents: $($said | ConvertTo-Json -Compress)" }; $said
}
# The connection is lost while a document is on its way. A document the desktop printed after that must arrive.
function Print-Over([string]$way) {
  $at = Get-Date; [ProbePrint]::Print($script:queue, "over-$way", 8, 2400); $null = Invoke-RestMethod -Method Post "$control/$way"; $said = [ordered]@{ printedMs = [int]((Get-Date) - $at).TotalMilliseconds }
  $came = try { Wait-For 'it' 90 { Find-Words $apps "(?m)^over-$way\r?$" } } catch { $null }; $said.it = if ($came) { Save-Document "over-$way.pdf" } else { 'lost' }; $said.itMs = [int]((Get-Date) - $at).TotalMilliseconds; $said.words = "$(Words | Where-Object { $_ -match 'rint' })"
  $said.queueMs = Wait-Queue 60; $next = Print-It "after-$way" 2 0 60; $next.pdf = Save-Document "after-$way.pdf"; if ($next.pdf -notlike '2 pages*') { throw "another document: $($next.pdf)" }; $said.next = $next; $said
}
App-Step 'printCut' { Print-Over 'cut' }
App-Step 'printCutHost' { Print-Over 'cut-host' }
App-Step 'printClose' {
  Close-Desktop; $at = Get-Date; $null = Wait-For 'the end of the printer' 20 { -not (Our-Queue) }; $gone = [int]((Get-Date) - $at).TotalMilliseconds; $null = Wait-For "the usual printer to be `"$($script:first)`" again" 10 { (Usual-Printer) -eq $script:first }
  [ordered]@{ goneMs = $gone; usual = Usual-Printer; ports = @(Get-PrinterPort | Where-Object { $_.Name -like 'Multitap*' }).Count }
}
App-Step 'printAgain' { $opened = Open-Desktop; $ms = Wait-Queue 30; $v = Print-It 'again' 1 0 60; $v.pdf = Save-Document 'again.pdf'; $v.readyMs = $opened.readyMs; $v.queueMs = $ms; $v }
# The Host starts anew in a session, as it does in an update: the stream comes back, and the usual printer from before is there after it.
App-Step 'printRestart' {
  $at = Get-Date; Restart-Service MultitapHost -Force; $null = Wait-For 'the Host service' 30 { Get-Service MultitapHost | Where-Object Status -eq Running }; $said = [ordered]@{ serviceMs = [int]((Get-Date) - $at).TotalMilliseconds }
  $said.back = Wait-For 'the stream again, or the desktop list' 90 { if (Host-Rows $at 200 | Where-Object { $_.values.stage -eq 10 }) { 'by itself' } elseif (Find-Words $apps '^Stream$') { 'the list' } }; $said.backMs = [int]((Get-Date) - $at).TotalMilliseconds
  if ($said.back -ne 'by itself') { $null = Open-Desktop }; $said.queueMs = Wait-Queue 60; Start-Sleep 3; Close-Desktop
  $null = Wait-For 'the end of the printer' 20 { -not (Our-Queue) }; $usual = try { Wait-For 'it' 15 { (Usual-Printer) -eq $script:first } } catch { $false }
  if (-not $usual) { throw "the usual printer was `"$($script:first)`" and is `"$(Usual-Printer)`" after the restart: $($said | ConvertTo-Json -Compress)" }; $said.usual = Usual-Printer; $said
}
App-Step 'printEnd' { if ((Server-State).sessions) { Close-Desktop }; $rows = @(Host-Rows $began 242); ($rows | ForEach-Object { "$($_.values.stage)/$($_.values.error)" }) -join ' ' }
