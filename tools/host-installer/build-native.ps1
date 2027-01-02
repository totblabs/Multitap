# Builds the Host executables (MultitapHost.exe, MultitapHostTool.exe) with the release
# configure options and runs the native fixtures.
#   powershell -ExecutionPolicy Bypass -File tools\host-installer\build-native.ps1 -Source apps\windows_host -Build .artifacts\host-native
param(
  [Parameter(Mandatory)][string]$Source,
  [Parameter(Mandatory)][string]$Build,
  [int]$Parallel = [Math]::Min(12, [Environment]::ProcessorCount),
  [switch]$SkipTests,
  [string]$ToolRoot = ''
)
$ErrorActionPreference = 'Stop'
$root = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
if ($ToolRoot) { $ToolRoot = (Resolve-Path -LiteralPath $ToolRoot).Path }
else { $ToolRoot = Join-Path $root '.tools' }
$Source = [IO.Path]::GetFullPath((Join-Path $root $Source)); $Build = [IO.Path]::GetFullPath((Join-Path $root $Build))
. (Join-Path $ToolRoot 'msvc-portable\env.ps1')
$cmake = Join-Path $ToolRoot 'cmake\cmake-3.31.8-windows-x86_64\bin\cmake.exe'
$git = Join-Path $ToolRoot 'git\cmd\git.exe'
$sdk = Join-Path $ToolRoot 'libvirtualdisplay\libvirtualdisplay-b6874684d82925d0d76f487d8e4ba3ec71c9721a'
$x264 = Join-Path $ToolRoot 'x264'
$nasm = Join-Path $ToolRoot 'nasm-2.16.03\nasm.exe'
$opusArchive = Join-Path $ToolRoot 'opus\1.6.1\opus-1.6.1.tar.gz'
foreach ($p in $Source, $cmake, $git, $sdk, $x264, $nasm, $opusArchive) { if (-not (Test-Path -LiteralPath $p)) { throw "missing: $p" } }

New-Item -ItemType Directory -Force $Build | Out-Null
# Opus is configured from the pinned local tarball only (no download).
$opusRoot = Join-Path $Build 'opus-src'
if (-not (Test-Path (Join-Path $opusRoot 'opus-1.6.1\CMakeLists.txt'))) {
  New-Item -ItemType Directory -Force $opusRoot | Out-Null
  Push-Location $opusRoot; try { & $cmake -E tar xzf $opusArchive; if ($LASTEXITCODE) { throw 'opus extract failed' } } finally { Pop-Location }
}
$opusSource = Join-Path $opusRoot 'opus-1.6.1'
$tree = Join-Path $Build 'tree'
# The sign-in streaming backend is not built: the in-stream sign-in screen
# is always off (signin_stream_preference.hpp signinStreamingEnabled() returns
# false), so no request can reach it, and leaving it out takes its SYSTEM code paths out of the service.
$configure = @('-S', $Source, '-B', $tree, '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release',
  "-DMULTITAP_NATIVE_DISPLAY_SDK=$sdk", "-DMULTITAP_X264_SRC=$($x264.Replace('\','/'))", "-DMULTITAP_NASM=$($nasm.Replace('\','/'))",
  "-DGIT_EXECUTABLE:FILEPATH=$git", '-DFETCHCONTENT_FULLY_DISCONNECTED=ON',
  "-DMULTITAP_OPUS_ARCHIVE:FILEPATH=$opusArchive", "-DFETCHCONTENT_SOURCE_DIR_MULTITAP_OPUS:PATH=$opusSource",
  '-DMULTITAP_PRIVATE_SIGNIN_DIAGNOSTIC_TRIAL=OFF', '-DMULTITAP_SIGNIN_BACKEND=OFF')
# The compiler uses every core for minutes, and somebody may be looking at this machine over a stream: below normal, and what it starts with
# it. The tests keep the priority this was started with (some of them measure time).
$self = Get-Process -Id $PID; $priority = $self.PriorityClass; $self.PriorityClass = 'BelowNormal'
& $cmake @configure; if ($LASTEXITCODE) { throw 'configure failed' }
& $cmake --build $tree --config Release --parallel $Parallel --target MultitapHost MultitapHostTool; if ($LASTEXITCODE) { throw 'build failed' }
if (-not $SkipTests) {
  $tests = @('MultitapHostColorParallelTest','MultitapHostTileMotionTest','MultitapHostStreamStartFailureTest','MultitapHostCaptureFollowTest','MultitapHostTrackBitrateTest','MultitapHostWorkerServiceBindingTest','MultitapHostWorkerExitFenceTest','MultitapHostWorkerSessionEndTest','MultitapHostSessionStopTest','MultitapHostDriveTest','MultitapHostDriveFsTest','MultitapHostDriveOpenTest','MultitapHostSideChannelFragmentsTest','MultitapHostCatalogMaintenanceTest','MultitapHostSigninNativeTest','MultitapHostSigninRestorationTest','MultitapHostSigninServiceAuthorityTest','MultitapHostSigninPreparationTest','MultitapHostSigninPreparationAuthorityTest','MultitapHostSigninBridgePolicyTest','MultitapHostSigninOwnedReleaseTest','MultitapHostDisplayV2ServiceTest','MultitapHostDisplayV2Test','MultitapHostDisplayV2CountTest','MultitapHostDisplayV2TraceTest',
    # Display readiness at rest (standby beside another display), what the Host offers and the activation that settles it.
    'MultitapHostServiceTest','MultitapHostNativeDisplayContractTest','MultitapHostNativeCcdModeReferenceTest','MultitapHostNativeReadinessModeReferenceTest','MultitapHostNativeDisplayTopologyTest','MultitapHostDisplayV2CaptureTest','MultitapHostInitialViewportTest','MultitapHostInitialProfileTracksTest','MultitapHostProfileTrackCapabilityTest','MultitapHostIdleWakeTest','MultitapHostDiagnosticsTest','MultitapHostSettingsRpcTest','MultitapHostWindowsAccountRecordTest','MultitapHostServiceControlSecurityTest','MultitapHostInstallerTest',
    # The finish of a first install (virtual display trust, device, selection) and what an unattended update reports without it.
    'MultitapHostPrerequisitesTest','MultitapHostUpdateTest',
    # What removing the Host takes away (device, driver package, the certificate Multitap added), and that an update removes none of it.
    'MultitapHostRemovalTest',
    # A connection that comes back (resume, side channels dialled again), the cursor's size above 100 %, standard accounts, Console.
    # USB: descriptor policy (shared vectors), session core, controller protection sequence (no driver installed).
    'MultitapHostUsbRedirectionTest',
    # The Host's own pointer device for a PC with no mouse (fake kernel over loopback, substituted controller).
    'MultitapHostPointerDeviceTest',
    # pointer-hold-v1: places become the movement of that device (against a model of Windows' pointer), and the way of its reports.
    'MultitapHostHeldPointerTest','MultitapHostPointerHoldTest',
    # gamepad-v1: the virtual Xbox 360 controllers (fake kernel over loopback, substituted controller).
    'MultitapHostGamepadDeviceTest', 'MultitapHostSpeakerDeviceTest',
    # The UAC helper's scope: SYSTEM on Winlogon of the unlocked session, and a security prompt in front.
    'MultitapHostSecureDesktopScopeTest','MultitapHostSecureDesktopBridgeTest',
    # lock-stream-v1: a stream that goes through Windows' lock: who may look and press when, and the worker's own lock loop.
    'MultitapHostLockStreamTest',
    # Printing: queue lifecycle with a substituted spooler (a queue that cannot be deleted is quarantined), listener.
    'MultitapHostPrintRedirectionTest',
    'MultitapHostResumeTest','MultitapHostChannelRedialTest','MultitapHostClipboardReconnectTest','MultitapHostHeldRecordTest','MultitapHostDisplayCallWatchTest','MultitapHostWorkerCommandsTest','MultitapHostClipboardFilesTest','MultitapHostClipboardHtmlTest','MultitapHostCursorTest','MultitapHostCursorShownSizeTest','MultitapHostStandardUserAccessTest','MultitapHostQemuConsoleTest',
    # The Console's 한/영: what the session's IME reading means, the wire, when the user's helper runs.
    'MultitapHostImeStateTest',
    # The stream's sound capture: opened again after any error or default device change, its journal record,
    # an even 10 ms cadence and PTS from the capture's position (then this PC's loopback for a moment, read only).
    'MultitapHostAudioCaptureControlTest',
    # sound-over-size-v1: the sound goes on while the picture changes its size (substituted devices, the real capture loop and Agent).
    'MultitapHostStreamSoundTest',
    # A physical PC's speakers while it is streamed: muted only after the record, the user's own mute left alone,
    # restored at the session's end and after a crashed worker (substituted endpoints; none is read or changed).
    'MultitapHostSpeakerMuteTest',
    # A desktop without a sound device: when Windows is asked, what the service does with it, every end of a stream (substituted speaker
    # and sound devices; nothing is plugged in), then a look at this PC's outputs, read only.
    'MultitapHostVirtualSpeakerTest',
    # Korean and English: every text of the installers, tray and service in both languages (docs/i18n.md).
    'MultitapHostUiTextTest',
    # A registration copied with the disk (full clone) is not used on another machine (host-machine-v1).
    'MultitapHostCredentialBindingTest','MultitapHostPendingConnectionTest',
    # The server connection Host settings shows: acknowledgement age, a reload that says connecting, a dial that turns stale.
    'MultitapHostBrokerStatusTest','MultitapHostAgentPublicationTest','MultitapHostCaptureLoopStatsTest','MultitapHostScrollDetectTest','MultitapHostLosslessMovesTest',
    # A capture left on GDI tries WGC again (capture_wgc_retry.hpp).
    'MultitapHostCaptureWgcRetryTest',
    # UDP media and the automatic rate: none ran here before 1.1.37; two had failed unseen since before 1.1.55.
    'MultitapHostUdpMediaTest','MultitapHostUdpMediaPathTest','MultitapHostUdpMediaLoopbackTest','MultitapHostUdpProbeTest','MultitapHostUdpProbeLoopbackTest',
    'MultitapHostUdpDirectTest','MultitapHostUdpDirectLoopbackTest','MultitapHostUdpTrackMediaTest','MultitapHostUdpTracksSessionTest','MultitapHostUdpTracksLoopbackTest',
    'MultitapHostBitrateControllerTest','MultitapHostUdpRateLoopTest',
    # The answer to a LOSS on NVENC: which long-term reference, and how many a stream's level holds (no GPU here;
    # the run on a GPU with the client's decoders is MultitapHostGpuH264InteropTest, by hand).
    'MultitapHostNvencOutputPolicyTest',
    # The frame rate a narrow path still carries a picture at (pure rules; the encoders' side is MultitapHostEncoderFrameRateTest, by hand).
    'MultitapHostPathFrameRateTest',
    # The rate a desktop's changed pictures really come at, which the encoder is told (pure rules).
    'MultitapHostArrivalFrameRateTest',
    # A desktop drawn again and again without changing is read less often (the rule, a model of the loop, the real wait).
    'MultitapHostStillRepaintTest',
    # Why Windows stopped without shutting down, from its own log (the rule, the record in a report, the wait).
    'MultitapHostWindowsStopTest',
    # What Windows noted about itself while it ran on (each report told once, whatever fails). Started as an administrator
    # it writes and reads a real private file and shows the reports of this PC.
    'MultitapHostLiveReportTest',
    # Where a program of the Host crashed: Windows' own record read by its fields, each told once, and the way to the place from children
    # of this test that really crash (no window; one of them leaves an event 1000 in this PC's log).
    'MultitapHostCrashPlaceTest',
    # The highest frame rate the Host says its encoder takes: kept during a stream and across a service start (pure rules).
    'MultitapHostRefreshCeilingTest',
    # ... and the file a service start takes it from. Started as an administrator it writes and reads real private
    # files; here it shows that a file anyone could have planted is no answer.
    'MultitapHostRefreshCeilingStoreTest',
    # host-awake-v1: the file of the keep-awake choice (the same two ways as the store above).
    'MultitapHostAwakeStoreTest',
    # keep-unlocked-v1: every rule on a Windows that is a table, its files, and that no test can reach a real setting.
    'MultitapHostKeepUnlockedTest',
    # The picture's size and capture rate under load: the Host's own and the client decoder's (stream_size.hpp).
    'MultitapHostStreamSizeTest')
  & $cmake --build $tree --config Release --parallel $Parallel --target @tests; if ($LASTEXITCODE) { throw 'test build failed' }
  $self.PriorityClass = $priority
  foreach ($t in $tests) { & (Join-Path $tree "$t.exe") | Out-Null; if ($LASTEXITCODE) { throw "test failed: $t" }; "ok $t" }
}
foreach ($e in 'MultitapHost.exe', 'MultitapHostTool.exe') { $p = Join-Path $tree $e; "{0} {1} {2}" -f $e, (Get-Item $p).VersionInfo.ProductVersion, (Get-FileHash $p).Hash.ToLowerInvariant() }
