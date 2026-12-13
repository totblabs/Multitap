' Import the plain Host installation tables into an empty database.
' cscript //nologo import-tables.vbs <empty-output-path> <directory> <package-code>
Option Explicit
Dim args, path, folder, fso, wi, db, table, tables, si
Set args = WScript.Arguments
If args.Count <> 3 Then WScript.Quit 2
path = args(0)
folder = args(1)
Set fso = CreateObject("Scripting.FileSystemObject")
If fso.FileExists(path) Or fso.FolderExists(path) Then WScript.Quit 3
Set wi = CreateObject("WindowsInstaller.Installer")
Set db = wi.OpenDatabase(path, 3)
db.Import folder, "codepage.idt"
tables = "Property Directory Component File Media Feature FeatureComponents " & _
         "ServiceInstall ServiceControl Registry Shortcut RemoveFile Upgrade LaunchCondition " & _
         "InstallExecuteSequence InstallUISequence _Validation Binary CustomAction"
For Each table In Split(tables)
  db.Import folder, table & ".idt"
Next
Set si = db.SummaryInformation(12)
si.Property(1) = CInt(949)
si.Property(2) = "Installation Database"
si.Property(3) = "Multitap Host"
si.Property(4) = "Multitap"
si.Property(7) = "x64;1042"
si.Property(9) = args(2)
si.Property(14) = CLng(500)
si.Property(15) = CLng(2)
si.Property(18) = "Multitap Windows MSI Author"
si.Persist
db.Commit
WScript.Echo "ok"
