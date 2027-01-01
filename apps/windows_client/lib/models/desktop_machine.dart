import 'package:flutter/material.dart';

import 'desktop_use.dart';
import 'stream_options.dart';
import 'stream_preparation.dart';
import 'virtual_display.dart';
import 'vm_resources.dart';
import 'console_preparation.dart';
import 'session_cleanup.dart';
import 'host_update.dart';
import 'desktop_organize.dart';
import 'thumbnail_privacy.dart';
import 'pc_power.dart';
import '../l10n/l10n.dart';

export 'desktop_use.dart';
export 'pc_power.dart' show PcPowerState;
export 'desktop_organize.dart' show DesktopOrganize;

enum MachineKind { pc, vm }

enum MachineStatus { ready, poweredOff, awaitingHost }

class DesktopMachine {
  const DesktopMachine({
    required this.id,
    required this.name,
    required this.description,
    required this.kind,
    required this.status,
    required this.specification,
    required this.accent,
    this.consoleInUse = false,
    this.consoleUse = DesktopUse.idle,
    this.consoleAccount,
    this.qemuAgentOff = false,
    this.samePc = false,
    this.formerId,
    this.consoleBrowserProtocol,
    this.vmAudio = false,
    this.audioState,
    this.localPcApproved = false,
    this.monitors = const [],
    this.hostOnline,
    this.thumbnailPrivacy,
    this.interactiveSession,
    this.windowsLocked = false,
    this.virtualDisplayReady,
    this.streamPreparation,
    this.powerState = 'unknown',
    this.powerCheckedAt,
    this.powerStale = true,
    this.powerBusy = false,
    this.powerCanForceStop = false,
    this.powerCanCycle = false,
    this.powerError,
    this.powerAction,
    this.powerTaskStatus,
    this.powerExitStatus,
    this.powerTaskAt,
    this.vmState,
    this.vmStateReason,
    this.vmStateRevision = 0,
    this.display = const VirtualDisplayState(),
    this.virtualMonitorControl = false,
    this.independentDisplayStreaming = false,
    this.initialViewport = false,
    this.viewportEncoderLimits = false,
    this.streamSize = false,
    this.streamSizeV2 = false,
    this.driveUnavailable,
    this.printUnavailable,
    this.profileTracks = false,
    this.resources = const VmResources(),
    this.consolePreparation = const ConsolePreparationState(),
    this.sessionCleanup = const SessionCleanupState(),
    this.maxBitrate,
    this.maxStreamFps = 60,
    this.hostUpdate = HostUpdateState.absent,
    this.hostMissingAfterUpdate,
    this.use = DesktopUse.idle,
    this.useAccount,
    this.organize = DesktopOrganize.none,
    this.pcPower = PcPowerState.absent,
  });

  final String id;
  final String name;
  final String description;
  final MachineKind kind;
  final MachineStatus status;
  final String specification;
  final Color accent;
  final String? consoleBrowserProtocol;
  bool get browserConsoleSupported =>
      kind == MachineKind.vm &&
      RegExp(r'^[a-zA-Z0-9][a-zA-Z0-9_-]{0,79}$').hasMatch(id) &&
      consoleBrowserProtocol == 'console-browser-v1';
  final bool vmAudio;

  /// The VM's sound card as the broker last read it: absent, present or
  /// pending; null when unknown (no card badge then).
  final String? audioState;
  final bool localPcApproved;
  final List<RemoteMonitor> monitors;
  final StreamPreparation? streamPreparation;
  final ThumbnailPrivacy? thumbnailPrivacy;
  final bool? hostOnline, interactiveSession, virtualDisplayReady;

  /// Windows is locked there and a connection shows its lock screen
  /// (lock-stream-v1). It is ready like any other meanwhile, with one monitor.
  final bool windowsLocked;
  final String powerState;
  final DateTime? powerCheckedAt;
  final bool powerStale, powerBusy, powerCanForceStop;

  /// The broker accepts 'power-cycle' for this desktop now (power-cycle-v1,
  /// server/src/power.mjs): its Windows stopped answering, and a restart may
  /// end in a power cut. A broker before 1.2.71 never reports it.
  final bool powerCanCycle;
  final String? powerError, powerAction, powerTaskStatus, powerExitStatus;

  /// A VM whose Proxmox the server does not use (now): an administrator
  /// switched that Proxmox off, or none is set up. It streams like any other,
  /// but nobody can start it, shut it down or open its Console from here.
  bool get withoutProxmox =>
      kind == MachineKind.vm && powerError == 'proxmox_not_configured';

  /// When the broker last read that task: for one that ended, its end.
  final DateTime? powerTaskAt;

  /// The broker's VM state machine (server/src/vm-state.mjs): the
  /// state this tile renders, a fixed reason code and a revision that only
  /// grows. Null from a broker before it (the tile then derives from the
  /// power and Host fields as before).
  final String? vmState, vmStateReason;
  final int vmStateRevision;

  bool _hostLostFor(String reason) =>
      kind == MachineKind.vm &&
      hostOnline != true &&
      vmState == 'host_lost' &&
      vmStateReason == reason;

  /// The broker says Windows stopped answering without a goodbye and has not
  /// come back within its limit (server/src/vm-state.mjs, "How a Host left"):
  /// waiting longer is not expected to help, a restart is.
  bool get windowsNotResponding => _hostLostFor('windows_not_responding');

  /// The Host is away past the time a Windows restart gets, with nothing
  /// saying Windows itself froze.
  bool get hostNotBack => _hostLostFor('host_not_back');

  /// Nobody can save anything on it from here before a restart.
  bool get unreachable => windowsNotResponding || hostNotBack;
  final VirtualDisplayState display;
  final bool virtualMonitorControl;
  final bool independentDisplayStreaming;
  final bool initialViewport;
  final bool viewportEncoderLimits;

  /// The Host and broker support stream-size-v1: full-size pictures within
  /// this client's decoder limits and portrait outputs up to 2160x3840.
  final bool streamSize;
  final bool streamSizeV2;

  /// A fixed reason the Host cannot share drives although the assignment allows
  /// them (drive_webclient_unavailable: the VM's WebClient service is
  /// disabled or missing); null when drives work or are not allowed.
  final String? driveUnavailable;

  /// A fixed reason the VM cannot offer its PC printer although the
  /// assignment allows printers (print_spooler_unavailable,
  /// print_driver_unavailable); null otherwise.
  final String? printUnavailable;
  final bool profileTracks;

  /// Console-profile group negotiation belongs to Proxmox VMs. Approved PCs
  /// use ordinary owned-output tracks even when their Host advertises it.
  bool get requiresProfileTracks => kind == MachineKind.vm && profileTracks;
  final VmResources resources;

  /// CPU/RAM/uptime describe the desktop now: a VM Proxmox reports running,
  /// or a PC whose Host is connected (it measures them itself).
  bool get resourcesRunning => kind == MachineKind.pc
      ? hostOnline == true
      : powerState == 'running' && !powerStale;
  final ConsolePreparationState consolePreparation;
  final SessionCleanupState sessionCleanup;

  /// bitrate-adaptive-v1 ceiling (automatic and manual up to it), or null for
  /// a released broker/host (manual 4-20 Mbps).
  final int? maxBitrate;

  /// The highest frame rate this desktop's Host says its encoder takes
  /// (refresh-ceiling-v1), 60 where it says none: a desktop without a
  /// graphics card, or an older Host.
  final int maxStreamFps;
  int get bitrateCeiling => maxBitrate ?? StreamOptions.legacyMaximumBitrate;

  /// Administrator accounts only; [HostUpdateState.absent] for everyone else.
  final HostUpdateState hostUpdate;

  /// The Host went away with the last update attempt and stayed away while
  /// the desktop runs (broker hostMissingAfterUpdate); null otherwise.
  final HostMissingAfterUpdate? hostMissingAfterUpdate;

  /// A connection holds the VM now (display only).
  final DesktopUse use;

  /// Who the other connection belongs to, when the broker names it.
  final String? useAccount;

  /// Proxmox tags and pool, this account's favourite and last use (desktop
  /// organising; empty from a broker before it).
  final DesktopOrganize organize;

  /// An approved PC's power (pc-power-v1): what its Host or the server's
  /// Wake-on-LAN can do now. [PcPowerState.absent] for VMs.
  final PcPowerState pcPower;
  bool get canRecoverConsole =>
      !samePc &&
      kind == MachineKind.vm &&
      // The broker refuses it while a Console connection holds the VM.
      !consoleInUse &&
      sessionCleanup.allowsEmergencyControl &&
      hostOnline == true &&
      consolePreparation.supported &&
      consolePreparation.available &&
      !consolePreparation.busy &&
      !display.busy &&
      !powerBusy &&
      status != MachineStatus.poweredOff;

  /// Fresh read-only owned topology, independent of permission to change it.
  /// The broker's stale flag is authoritative; this PC's clock is not.
  int? get verifiedOwnedDisplayCount {
    final count = display.activeCount;
    if (hostOnline != true ||
        virtualDisplayReady != true ||
        status == MachineStatus.poweredOff ||
        powerBusy ||
        sessionCleanup.pending ||
        display.stale ||
        display.busy ||
        display.error != null ||
        display.checkedAt == null ||
        (count != 1 && count != 2) ||
        monitors.length != count) {
      return null;
    }
    final ids = monitors.map((monitor) => monitor.id).toSet();
    return ids.length == count &&
            ids.contains('0') &&
            (count == 1 || ids.contains('1'))
        ? count
        : null;
  }

  bool get canConfigureDisplays =>
      !sessionCleanup.pending &&
      virtualMonitorControl &&
      display.supported &&
      hostOnline == true &&
      !display.stale &&
      !display.busy &&
      !powerBusy &&
      status != MachineStatus.poweredOff;

  bool get canStart => kind == MachineKind.pc
      ? _pcCan('start')
      : kind == MachineKind.vm &&
            !powerStale &&
            !powerBusy &&
            !display.busy &&
            powerState == 'stopped';
  bool get canShutdown => kind == MachineKind.pc
      ? _pcCan('shutdown')
      : kind == MachineKind.vm &&
            !powerStale &&
            !powerBusy &&
            !display.busy &&
            powerState == 'running';
  bool get canReboot => kind == MachineKind.pc ? _pcCan('reboot') : canShutdown;

  /// What 다시 시작 asks the broker for. Proxmox restarts a VM by asking
  /// Windows to shut down, which a frozen Windows does not do.
  String get restartAction =>
      windowsNotResponding && powerCanCycle ? 'power-cycle' : 'reboot';

  /// This account's 종료 or 다시 시작 that Windows took and that the server
  /// follows until the PC has turned off. Another may be asked meanwhile:
  /// whoever sees that a 다시 시작 hangs can try 종료. A server that follows
  /// none never tells of one as running.
  bool get pcPowerFollowed =>
      kind == MachineKind.pc &&
      powerTaskStatus == 'running' &&
      (powerAction == 'shutdown' || powerAction == 'reboot');

  /// Why this client refuses a PC power [action] before sending it (null:
  /// send it); [pending] is this client's own request still running.
  String? pcPowerRefusal(String action, {bool pending = false}) =>
      (pending || powerBusy) && !pcPowerFollowed
      ? 'power_in_progress'
      : !pcPower.supported ||
            !const {'start', 'shutdown', 'reboot'}.contains(action)
      ? 'invalid_power_action'
      : action == 'start' && hostOnline != true && pcPower.wakeRefusal != null
      ? pcPower.wakeRefusal
      : !_pcCan(action)
      ? 'invalid_power_state'
      : null;

  /// A PC action the broker offers now: 켜기 only while the Host is offline,
  /// 종료 and 다시 시작 only while it is online.
  bool _pcCan(String action) =>
      pcPower.actions.contains(action) &&
      (!powerBusy || pcPowerFollowed) &&
      !display.busy &&
      (action == 'start' ? hostOnline != true : hostOnline == true);

  /// 정지 (Proxmox stop, immediate power-off): while the broker says this
  /// account may stop the VM now ([powerCanForceStop]): a running VM that is
  /// idle, or still in this account's own 종료 (a shutdown Windows does not
  /// finish). A broker without client stop never reports it, so
  /// 정지 stays unavailable there.
  bool get canStop =>
      kind == MachineKind.vm &&
      powerCanForceStop &&
      !powerStale &&
      !display.busy &&
      powerState == 'running';
  DesktopMachine withPower({
    required String state,
    required DateTime? checkedAt,
    required bool stale,
    required bool busy,
    bool canForceStop = false,
    String? error,
    String? action,
    String? taskStatus,
    String? exitStatus,
    DateTime? taskAt,
  }) => DesktopMachine(
    id: id,
    name: name,
    description: description,
    kind: kind,
    status: state == 'stopped' && !stale
        ? MachineStatus.poweredOff
        : state == 'running' && !stale && status == MachineStatus.poweredOff
        ? MachineStatus.awaitingHost
        : status,
    specification: specification,
    accent: accent,
    consoleInUse: consoleInUse,
    consoleUse: consoleUse,
    consoleAccount: consoleAccount,
    samePc: samePc,
    formerId: formerId,
    qemuAgentOff: qemuAgentOff,
    consoleBrowserProtocol: consoleBrowserProtocol,
    vmAudio: vmAudio,
    audioState: audioState,
    localPcApproved: localPcApproved,
    monitors: monitors,
    hostOnline: hostOnline,
    thumbnailPrivacy: thumbnailPrivacy,
    interactiveSession: interactiveSession,
    windowsLocked: windowsLocked,
    virtualDisplayReady: virtualDisplayReady,
    streamPreparation: streamPreparation,
    consolePreparation: consolePreparation,
    sessionCleanup: sessionCleanup,
    powerState: state,
    powerCheckedAt: checkedAt,
    powerStale: stale,
    powerBusy: busy,
    powerCanForceStop: canForceStop,
    powerCanCycle: powerCanCycle,
    powerError: error,
    powerAction: action,
    powerTaskStatus: taskStatus,
    powerExitStatus: exitStatus,
    powerTaskAt: taskAt,
    vmState: vmState,
    vmStateReason: vmStateReason,
    vmStateRevision: vmStateRevision,
    display: display,
    virtualMonitorControl: virtualMonitorControl,
    independentDisplayStreaming: independentDisplayStreaming,
    initialViewport: initialViewport,
    viewportEncoderLimits: viewportEncoderLimits,
    streamSize: streamSize,
    streamSizeV2: streamSizeV2,
    driveUnavailable: driveUnavailable,
    printUnavailable: printUnavailable,
    profileTracks: profileTracks,
    resources: resources,
    maxBitrate: maxBitrate,
    maxStreamFps: maxStreamFps,
    hostUpdate: hostUpdate,
    hostMissingAfterUpdate: hostMissingAfterUpdate,
    use: use,
    useAccount: useAccount,
    organize: organize,
    pcPower: pcPower,
  );

  DesktopMachine withDisplay(VirtualDisplayState state) => DesktopMachine(
    id: id,
    name: name,
    description: description,
    kind: kind,
    status: status,
    specification: specification,
    accent: accent,
    consoleInUse: consoleInUse,
    consoleUse: consoleUse,
    consoleAccount: consoleAccount,
    samePc: samePc,
    formerId: formerId,
    qemuAgentOff: qemuAgentOff,
    consoleBrowserProtocol: consoleBrowserProtocol,
    vmAudio: vmAudio,
    audioState: audioState,
    localPcApproved: localPcApproved,
    monitors: monitors,
    hostOnline: hostOnline,
    thumbnailPrivacy: thumbnailPrivacy,
    interactiveSession: interactiveSession,
    windowsLocked: windowsLocked,
    virtualDisplayReady: virtualDisplayReady,
    streamPreparation: streamPreparation,
    consolePreparation: consolePreparation,
    sessionCleanup: sessionCleanup,
    powerState: powerState,
    powerCheckedAt: powerCheckedAt,
    powerStale: powerStale,
    powerBusy: powerBusy,
    powerCanForceStop: powerCanForceStop,
    powerCanCycle: powerCanCycle,
    powerError: powerError,
    powerAction: powerAction,
    powerTaskStatus: powerTaskStatus,
    powerExitStatus: powerExitStatus,
    powerTaskAt: powerTaskAt,
    vmState: vmState,
    vmStateReason: vmStateReason,
    vmStateRevision: vmStateRevision,
    display: state,
    virtualMonitorControl: virtualMonitorControl,
    independentDisplayStreaming: independentDisplayStreaming,
    initialViewport: initialViewport,
    viewportEncoderLimits: viewportEncoderLimits,
    streamSize: streamSize,
    streamSizeV2: streamSizeV2,
    driveUnavailable: driveUnavailable,
    printUnavailable: printUnavailable,
    profileTracks: profileTracks,
    resources: resources,
    maxBitrate: maxBitrate,
    maxStreamFps: maxStreamFps,
    hostUpdate: hostUpdate,
    hostMissingAfterUpdate: hostMissingAfterUpdate,
    use: use,
    useAccount: useAccount,
    organize: organize,
    pcPower: pcPower,
  );

  DesktopMachine withResources(VmResources sample) => DesktopMachine(
    id: id,
    name: name,
    description: description,
    kind: kind,
    status: status,
    specification: specification,
    accent: accent,
    consoleInUse: consoleInUse,
    consoleUse: consoleUse,
    consoleAccount: consoleAccount,
    samePc: samePc,
    formerId: formerId,
    qemuAgentOff: qemuAgentOff,
    consoleBrowserProtocol: consoleBrowserProtocol,
    vmAudio: vmAudio,
    audioState: audioState,
    localPcApproved: localPcApproved,
    monitors: monitors,
    hostOnline: hostOnline,
    thumbnailPrivacy: thumbnailPrivacy,
    interactiveSession: interactiveSession,
    windowsLocked: windowsLocked,
    virtualDisplayReady: virtualDisplayReady,
    streamPreparation: streamPreparation,
    consolePreparation: consolePreparation,
    sessionCleanup: sessionCleanup,
    powerState: powerState,
    powerCheckedAt: powerCheckedAt,
    powerStale: powerStale,
    powerBusy: powerBusy,
    powerCanForceStop: powerCanForceStop,
    powerCanCycle: powerCanCycle,
    powerError: powerError,
    powerAction: powerAction,
    powerTaskStatus: powerTaskStatus,
    powerExitStatus: powerExitStatus,
    powerTaskAt: powerTaskAt,
    vmState: vmState,
    vmStateReason: vmStateReason,
    vmStateRevision: vmStateRevision,
    display: display,
    virtualMonitorControl: virtualMonitorControl,
    independentDisplayStreaming: independentDisplayStreaming,
    initialViewport: initialViewport,
    viewportEncoderLimits: viewportEncoderLimits,
    streamSize: streamSize,
    streamSizeV2: streamSizeV2,
    driveUnavailable: driveUnavailable,
    printUnavailable: printUnavailable,
    profileTracks: profileTracks,
    resources: sample,
    maxBitrate: maxBitrate,
    maxStreamFps: maxStreamFps,
    hostUpdate: hostUpdate,
    hostMissingAfterUpdate: hostMissingAfterUpdate,
    use: use,
    useAccount: useAccount,
    organize: organize,
    pcPower: pcPower,
  );

  DesktopMachine withOrganize(DesktopOrganize value) => DesktopMachine(
    id: id,
    name: name,
    description: description,
    kind: kind,
    status: status,
    specification: specification,
    accent: accent,
    consoleInUse: consoleInUse,
    consoleUse: consoleUse,
    consoleAccount: consoleAccount,
    samePc: samePc,
    formerId: formerId,
    qemuAgentOff: qemuAgentOff,
    consoleBrowserProtocol: consoleBrowserProtocol,
    vmAudio: vmAudio,
    audioState: audioState,
    localPcApproved: localPcApproved,
    monitors: monitors,
    hostOnline: hostOnline,
    thumbnailPrivacy: thumbnailPrivacy,
    interactiveSession: interactiveSession,
    windowsLocked: windowsLocked,
    virtualDisplayReady: virtualDisplayReady,
    streamPreparation: streamPreparation,
    consolePreparation: consolePreparation,
    sessionCleanup: sessionCleanup,
    powerState: powerState,
    powerCheckedAt: powerCheckedAt,
    powerStale: powerStale,
    powerBusy: powerBusy,
    powerCanForceStop: powerCanForceStop,
    powerCanCycle: powerCanCycle,
    powerError: powerError,
    powerAction: powerAction,
    powerTaskStatus: powerTaskStatus,
    powerExitStatus: powerExitStatus,
    powerTaskAt: powerTaskAt,
    vmState: vmState,
    vmStateReason: vmStateReason,
    vmStateRevision: vmStateRevision,
    display: display,
    virtualMonitorControl: virtualMonitorControl,
    independentDisplayStreaming: independentDisplayStreaming,
    initialViewport: initialViewport,
    viewportEncoderLimits: viewportEncoderLimits,
    streamSize: streamSize,
    streamSizeV2: streamSizeV2,
    driveUnavailable: driveUnavailable,
    printUnavailable: printUnavailable,
    profileTracks: profileTracks,
    resources: resources,
    maxBitrate: maxBitrate,
    maxStreamFps: maxStreamFps,
    hostUpdate: hostUpdate,
    hostMissingAfterUpdate: hostMissingAfterUpdate,
    use: use,
    useAccount: useAccount,
    organize: value,
    pcPower: pcPower,
  );

  /// The same desktop with a changed PC power state (절전하지 않기 answered).
  DesktopMachine withPcPower(PcPowerState value) => DesktopMachine(
    id: id,
    name: name,
    description: description,
    kind: kind,
    status: status,
    specification: specification,
    accent: accent,
    consoleInUse: consoleInUse,
    consoleUse: consoleUse,
    consoleAccount: consoleAccount,
    samePc: samePc,
    formerId: formerId,
    qemuAgentOff: qemuAgentOff,
    consoleBrowserProtocol: consoleBrowserProtocol,
    vmAudio: vmAudio,
    audioState: audioState,
    localPcApproved: localPcApproved,
    monitors: monitors,
    hostOnline: hostOnline,
    thumbnailPrivacy: thumbnailPrivacy,
    interactiveSession: interactiveSession,
    windowsLocked: windowsLocked,
    virtualDisplayReady: virtualDisplayReady,
    streamPreparation: streamPreparation,
    consolePreparation: consolePreparation,
    sessionCleanup: sessionCleanup,
    powerState: powerState,
    powerCheckedAt: powerCheckedAt,
    powerStale: powerStale,
    powerBusy: powerBusy,
    powerCanForceStop: powerCanForceStop,
    powerCanCycle: powerCanCycle,
    powerError: powerError,
    powerAction: powerAction,
    powerTaskStatus: powerTaskStatus,
    powerExitStatus: powerExitStatus,
    powerTaskAt: powerTaskAt,
    vmState: vmState,
    vmStateReason: vmStateReason,
    vmStateRevision: vmStateRevision,
    display: display,
    virtualMonitorControl: virtualMonitorControl,
    independentDisplayStreaming: independentDisplayStreaming,
    initialViewport: initialViewport,
    viewportEncoderLimits: viewportEncoderLimits,
    streamSize: streamSize,
    streamSizeV2: streamSizeV2,
    driveUnavailable: driveUnavailable,
    printUnavailable: printUnavailable,
    profileTracks: profileTracks,
    resources: resources,
    maxBitrate: maxBitrate,
    maxStreamFps: maxStreamFps,
    hostUpdate: hostUpdate,
    hostMissingAfterUpdate: hostMissingAfterUpdate,
    use: use,
    useAccount: useAccount,
    organize: organize,
    pcPower: value,
  );

  DesktopMachine withHostUpdate(HostUpdateState state) => DesktopMachine(
    id: id,
    name: name,
    description: description,
    kind: kind,
    status: status,
    specification: specification,
    accent: accent,
    consoleInUse: consoleInUse,
    consoleUse: consoleUse,
    consoleAccount: consoleAccount,
    samePc: samePc,
    formerId: formerId,
    qemuAgentOff: qemuAgentOff,
    consoleBrowserProtocol: consoleBrowserProtocol,
    vmAudio: vmAudio,
    audioState: audioState,
    localPcApproved: localPcApproved,
    monitors: monitors,
    hostOnline: hostOnline,
    thumbnailPrivacy: thumbnailPrivacy,
    interactiveSession: interactiveSession,
    windowsLocked: windowsLocked,
    virtualDisplayReady: virtualDisplayReady,
    streamPreparation: streamPreparation,
    powerState: powerState,
    powerCheckedAt: powerCheckedAt,
    powerStale: powerStale,
    powerBusy: powerBusy,
    powerCanForceStop: powerCanForceStop,
    powerCanCycle: powerCanCycle,
    powerError: powerError,
    powerAction: powerAction,
    powerTaskStatus: powerTaskStatus,
    powerExitStatus: powerExitStatus,
    powerTaskAt: powerTaskAt,
    vmState: vmState,
    vmStateReason: vmStateReason,
    vmStateRevision: vmStateRevision,
    display: display,
    virtualMonitorControl: virtualMonitorControl,
    independentDisplayStreaming: independentDisplayStreaming,
    initialViewport: initialViewport,
    viewportEncoderLimits: viewportEncoderLimits,
    streamSize: streamSize,
    streamSizeV2: streamSizeV2,
    driveUnavailable: driveUnavailable,
    printUnavailable: printUnavailable,
    profileTracks: profileTracks,
    resources: resources,
    consolePreparation: consolePreparation,
    sessionCleanup: sessionCleanup,
    maxBitrate: maxBitrate,
    maxStreamFps: maxStreamFps,
    hostUpdate: state,
    hostMissingAfterUpdate: hostMissingAfterUpdate,
    use: use,
    useAccount: useAccount,
    organize: organize,
    pcPower: pcPower,
  );

  /// A console connection holds this VM: the tile offers 'Console 끊고 연결'.
  final bool consoleInUse;

  /// Whose console that is, for the questions before it is cut off: idle where
  /// the broker does not say. Never on the tile.
  final DesktopUse consoleUse;
  final String? consoleAccount;

  /// What a restart, a shutdown or a stop cuts off now, as one line of its
  /// question: whose console or stream. Null while nobody is connected. (A
  /// console that is open lets no stream start.)
  String? get cutsOff => consoleInUse
      ? consoleUse.endsConsole(consoleAccount)
      : use.endsConnection(useAccount);

  /// The VM's Proxmox option for the QEMU guest agent is off (broker
  /// qemuAgentOff); the tile shows a badge on its picture.
  final bool qemuAgentOff;

  /// This desktop's Host runs on the PC this app runs on (same_pc.dart).
  /// A connection would move every window, the app included, onto the Host's
  /// virtual display, so the desktop is never ready to connect from here.
  final bool samePc;

  /// The id this desktop had before it became a VM or a local PC
  /// (desktop_id.dart).
  final String? formerId;

  /// A stream can start now. Not while a Console connection holds the VM:
  /// the broker refuses the stream (console_busy) whether or not that
  /// Console reserved the display, so the tile offers 'Console 끊고 연결'.
  bool get isReady =>
      !samePc &&
      status == MachineStatus.ready &&
      !consoleInUse &&
      !powerBusy &&
      !display.busy &&
      !sessionCleanup.pending;
  String get kindLabel => kind == MachineKind.pc ? 'Windows PC' : 'Windows VM';

  /// Cleanup outlived its normal wait (see [SessionCleanupState.stalledAt]).
  /// Streaming stays blocked either way; only the broker clears the barrier.
  bool get cleanupStalled => sessionCleanup.stalled;

  /// Plain cause of a stalled cleanup. Never states that restoration
  /// succeeded: the barrier is still present.
  String get cleanupCause => switch (sessionCleanup.phase) {
    'recovery_required' => l10n.hostCouldntConfirmScreenWas,
    'awaiting_capabilities' => l10n.hostReportedScreenWasRestored,
    _ => l10n.hostCouldntConfirmTimePrevious,
  };

  /// Fixed broker phase label for comparison with administrator diagnostics.
  String get cleanupEvidence => switch (sessionCleanup.phase) {
    'recovery_required' => l10n.hostReportRestoreUnconfirmed,
    'awaiting_capabilities' => l10n.restoreReportedWaitingScreenCheck,
    'unknown' => l10n.hostCheckTimedOut,
    _ => l10n.endCheckDelayed,
  };

  /// Next step offered for a stalled cleanup.
  String get cleanupNextStep => !sessionCleanup.workerQuiescent
      ? l10n.endPreviousStreamingIsntConfirmed
      : l10n.refreshCheckAgainIfKeeps;

  String get streamReadiness {
    if (samePc) return l10n.samePcMessage;
    if (sessionCleanup.pending) {
      if (!cleanupStalled) return l10n.checkingPreviousConnectionEndedScreen;
      return l10n.connectingBlockedBecauseScreenRestore;
    }
    if (consoleInUse) return l10n.useConsole;
    if (display.busy) return l10n.settingUpVirtualDisplayYou;
    if (isReady) return l10n.cantStartConnectionRightNow;
    if (status == MachineStatus.poweredOff) return l10n.desktopOff;
    if (hostOnline == false) return l10n.desktopIsntResponding;
    if (hostOnline == true) {
      if (streamPreparation != null) return streamPreparation!.detail;
      if (virtualDisplayReady == false) {
        return l10n.virtualDisplayIsntReadyTell;
      }
      if (interactiveSession == false) return StreamPreparation.session.detail;
      return l10n.checkingWhetherStreamingReady;
    }
    return l10n.waitingHostConnect;
  }

  String? get streamReadinessBadge {
    if (powerBusy) return l10n.switchingPower;
    if (sessionCleanup.pending) return cleanupStalled ? l10n.restoreUnconfirmed : l10n.restoringScreen;
    if (display.busy) return l10n.settingUpScreen;
    if (isReady) return null;
    if (status == MachineStatus.poweredOff) return l10n.poweredOff;
    if (hostOnline == false) return l10n.offline;
    if (hostOnline == true && streamPreparation != null) {
      return streamPreparation!.badge;
    }
    if (virtualDisplayReady == false) return l10n.screenSetup;
    if (interactiveSession == false) return StreamPreparation.session.badge;
    return l10n.waiting;
  }
}
