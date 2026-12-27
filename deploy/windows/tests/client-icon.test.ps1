param([string]$Output)
# The desktop icon in Install-Client.ps1: what the setup answers about it, and a desktop without a usable
# folder. Which folder the setup takes is in apps/windows_host/src/setup_client_installation_test.cpp. The
# functions are taken out of the script and the setup's answers are made up here: nothing is installed,
# started or written, and no folder of a desktop is looked at.
$ErrorActionPreference='Stop'
$cases=0
function Assert-QA([bool]$condition,[string]$message){$script:cases++;if(-not $condition){throw "FAIL: $message"}}
$tokens=$null;$errors=$null
$script=[Management.Automation.Language.Parser]::ParseFile((Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../Install-Client.ps1')).Path,[ref]$tokens,[ref]$errors)
Assert-QA ($errors.Count -eq 0) 'Install-Client.ps1 parses'
foreach($name in 'Words','Invoke-ClientSetupRequest','Request-ClientShortcut','Get-ClientDesktopShortcut'){
  $found=$script.Find({param($node)$node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq $name},$true)
  Assert-QA ($null -ne $found) "Install-Client.ps1 has $name"
  . ([scriptblock]::Create($found.Extent.Text))
}
$ClientLanguage='en'
$progress=New-Object psobject;$progress|Add-Member -MemberType ScriptMethod -Name Write -Value {param($text)$script:asked=$text}
$progressReader=New-Object psobject;$progressReader|Add-Member -MemberType ScriptMethod -Name ReadLineAsync -Value {[Threading.Tasks.Task]::FromResult([string]$script:setupSays)}
function Get-Answer([string]$line){$script:setupSays=$line;try{return @{said=(Request-ClientShortcut '1.0.6');refused=''}}catch{return @{said=$null;refused=[string]$_.Exception.Message}}}

$made=Get-Answer 'payload-v1|ok'
Assert-QA ($asked -ceq "-6|shortcut-v1|client|1.0.6`n") 'the request keeps its form'
Assert-QA ($null -eq $made.said -and -not $made.refused) 'an icon on the own desktop needs no word'
foreach($answer in @(@('payload-v1|icon|public|desktop_on_network','public, desktop_on_network'),@('payload-v1|icon|none|desktop_missing','none, desktop_missing'),@('payload-v1|icon|none|shortcut_write_failed','none, shortcut_write_failed'))){
  $made=Get-Answer $answer[0]
  Assert-QA ($made.said -ceq $answer[1] -and -not $made.refused) "$($answer[0]) ends nothing and is told"
}
foreach($answer in 'payload-v1|icon|elsewhere|desktop_missing','payload-v1|icon|none|Desktop missing','payload-v1|icon|none|','payload-v1|icon|none|x|y',''){
  $made=Get-Answer $answer
  Assert-QA ($null -eq $made.said -and $made.refused) "an answer of another form is refused ($answer)"
}
$made=Get-Answer 'payload-v1|error|shortcut_foreign'
Assert-QA ($made.refused -match 'Code: shortcut_foreign\.') "another program's icon of this name still ends the installation"

# Windows gives no folder when the desktop's is gone or on a drive that an elevated program does not see.
Assert-QA ($null -eq (Get-ClientDesktopShortcut '')) 'no folder, no shortcut to look at'
Assert-QA ($null -eq (Get-ClientDesktopShortcut '\\server.invalid\people\Desktop')) 'a desktop on the network is not looked at'
Assert-QA ((Get-ClientDesktopShortcut 'C:\Users\someone\Desktop') -ceq 'C:\Users\someone\Desktop\Multitap.lnk') 'the shortcut on a desktop of this PC'
Assert-QA ((Get-ClientDesktopShortcut '?:\Desktop') -ceq '?:\Desktop\Multitap.lnk') 'a drive that PowerShell does not know stops nothing'
# The installation itself asks for the folder through that function only.
$asks=@($script.FindAll({param($node)$node -is [Management.Automation.Language.InvokeMemberExpressionAst] -and $node.Extent.Text -match "GetFolderPath\('Desktop'\)"},$true))
$command=$asks[0];while($command -and $command -isnot [Management.Automation.Language.CommandAst]){$command=$command.Parent}
Assert-QA ($asks.Count -eq 1 -and $command -and $command.GetCommandName() -ceq 'Get-ClientDesktopShortcut') 'the desktop folder goes through Get-ClientDesktopShortcut'

$result=[ordered]@{kind='client-icon';cases=$cases;processExecuted=$false;installedFilesChanged=$false}
if($Output){$result|ConvertTo-Json|Set-Content -LiteralPath $Output -Encoding UTF8}
$result|ConvertTo-Json -Compress
