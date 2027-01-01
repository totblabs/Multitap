# Android's emulator on a throwaway Windows of GitHub's (hardware help through the Windows Hypervisor Platform, which is on there):
#   emulator.ps1 -Gpu swiftshader_indirect -Api 34 -Out <folder>     installs what is missing, starts it and waits until Android is up.
# Without a sound card and a graphics card; the screen is small, so that the four processors have something left for the desktop beside it.
param([string]$Gpu = 'swiftshader_indirect', [string]$Api = '34', [Parameter(Mandatory)][string]$Out, [string]$Size = '1072x480', [int]$Cores = 2)
$ErrorActionPreference = 'Stop'; if ($env:MULTITAP_THROWAWAY_MACHINE -ne 'yes') { throw 'Set MULTITAP_THROWAWAY_MACHINE=yes on a machine made for this.' }
(Get-Process -Id $PID).PriorityClass = 'Normal'; New-Item -ItemType Directory -Force $Out | Out-Null; $Out = (Resolve-Path $Out).Path
$sdk = $env:ANDROID_HOME; $tools = "$sdk\cmdline-tools\latest\bin"; $image = "system-images;android-$Api;google_apis;x86_64"
$env:ANDROID_USER_HOME = "$env:USERPROFILE\.android"; $env:ANDROID_AVD_HOME = "$env:ANDROID_USER_HOME\avd"; New-Item -ItemType Directory -Force $env:ANDROID_AVD_HOME | Out-Null
$env:JAVA_HOME = $env:JAVA_HOME_21_X64; $env:PATH = "$env:JAVA_HOME\bin;$sdk\platform-tools;$env:PATH"
$began = Get-Date; function Since { [int]((Get-Date) - $began).TotalSeconds }
[IO.File]::WriteAllText("$Out\yes.txt", "y`r`n" * 60)
cmd /c "`"$tools\sdkmanager.bat`" --licenses < `"$Out\yes.txt`" > `"$Out\sdkmanager.log`" 2>&1"
cmd /c "`"$tools\sdkmanager.bat`" --install emulator platform-tools `"$image`" < `"$Out\yes.txt`" >> `"$Out\sdkmanager.log`" 2>&1"
if ($LASTEXITCODE -or -not (Test-Path "$sdk\system-images\android-$Api")) { Get-Content "$Out\sdkmanager.log" -Tail 20; throw "sdkmanager $LASTEXITCODE" }; "installed after $(Since) s"
cmd /c "echo no| `"$tools\avdmanager.bat`" create avd --force --name probe --package `"$image`" --device pixel_c > `"$Out\avdmanager.log`" 2>&1"
$ini = "$env:ANDROID_AVD_HOME\probe.avd\config.ini"; if (-not (Test-Path $ini)) { Get-Content "$Out\avdmanager.log" -Tail 20; throw 'no AVD' }
# avdmanager may not know a new Android's number (../android-device-qa/emulator.sh); the size and the keyboard of a tablet that lies on its side, and no hole for a camera.
$w, $h = $Size -split 'x'
foreach ($f in $ini, "$env:ANDROID_AVD_HOME\probe.ini") { $lines = @(Get-Content $f | Where-Object { $_ -notmatch '^(target|hw\.lcd\.|disk\.dataPartition|hw\.keyboard=|skin|showDeviceFrame|hw\.initialOrientation)' }) + "target=android-$Api"; [IO.File]::WriteAllLines($f, $lines) }
Add-Content $ini "hw.lcd.width=$w`r`nhw.lcd.height=$h`r`nhw.lcd.density=$([int]($h / 3))`r`ndisk.dataPartition.size=6G`r`nhw.keyboard=no`r`nhw.initialOrientation=portrait"
$arguments = "-avd probe -no-window -no-audio -no-boot-anim -no-snapshot -gpu $Gpu -feature -Vulkan -memory 3072 -cores $Cores -accel on"
$emulator = Start-Process "$sdk\emulator\emulator.exe" -ArgumentList $arguments -RedirectStandardOutput "$Out\emulator.log" -RedirectStandardError "$Out\emulator-errors.log" -PassThru -WindowStyle Hidden; $null = $emulator.Handle
while ($true) {
  if ($emulator.HasExited) { Get-Content "$Out\emulator.log", "$Out\emulator-errors.log" -Tail 20; throw "the emulator ended with $($emulator.ExitCode)" }
  if ("$(cmd /c 'adb shell getprop sys.boot_completed 2>nul')".Trim() -eq '1') { break }; if ((Since) -gt 600) { throw 'Android is not up after 10 minutes' }; Start-Sleep 2
}
foreach ($a in 'window_animation_scale', 'transition_animation_scale', 'animator_duration_scale') { adb shell settings put global $a 0 }
adb shell settings put secure immersive_mode_confirmations confirmed; adb shell settings put system screen_off_timeout 1800000; adb shell settings put global hide_error_dialogs 1; adb shell input keyevent 82
"Android $("$(adb shell getprop ro.build.version.release)".Trim()) up after $(Since) s"; [IO.File]::WriteAllText("$Out\emulator.pid", "$($emulator.Id)")
# Should it end while somebody still needs it, the time and its code stand in emulator-ended.txt.
$null = Start-Process powershell.exe -WindowStyle Hidden -ArgumentList '-NoProfile', '-Command', "`"`$p = Get-Process -Id $($emulator.Id); `$null = `$p.Handle; `$p.WaitForExit(); [IO.File]::WriteAllText('$Out\emulator-ended.txt', (Get-Date).ToString('HH:mm:ss') + ' ' + `$p.ExitCode)`""
