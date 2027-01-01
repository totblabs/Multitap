import '../l10n/l10n.dart';

/// Power of an approved physical PC (pc-power-v1, broker pc-power.mjs):
/// 종료 and 다시 시작 through the PC's
/// Host, 켜기 by Wake-on-LAN from the server or from a connected Host on the
/// PC's network (wake-relay-v1). No 정지 for a PC.
const pcPowerProtocol = 'pc-power-v1';

class PcPowerState {
  const PcPowerState({
    this.supported = false,
    this.actions = const {},
    this.wake = false,
    this.wakeSender,
    this.wakeNetwork,
    this.awake,
  });

  /// A broker before pc-power-v1, or a VM: no PC power at all.
  static const absent = PcPowerState();

  /// The broker offers PC power for this desktop.
  final bool supported;

  /// What may be asked now: 'shutdown' and 'reboot' while the Host is
  /// online and announced them (none from a Host before pc-power-v1),
  /// 'start' while the PC is offline and the server knows its wake address.
  final Set<String> actions;

  /// The server knows a wake address of this PC (never the address itself).
  final bool wake;

  /// Who would send the wake signal now (wake-relay-v1): 'server', 'host' (a
  /// connected Host on the PC's network) or 'none'. Null from a server before
  /// it, which sends by itself or fails when asked.
  final String? wakeSender;

  /// Beside a [wakeSender] of 'none', what the PC told the server of its own
  /// network: 'known' (no connected Host is on it now), 'none' (its Host has
  /// named no network yet: no cable, or no router) or 'untold' (its Host is
  /// from before wake-relay-v1). Null from a server that does not say.
  final String? wakeNetwork;

  /// 절전하지 않기 (host-awake-v1): whether the PC's Host asks Windows not to
  /// put the PC to sleep by itself. Told only while the PC is on and its Host
  /// can do so; null otherwise (no switch is shown then).
  final bool? awake;

  /// This state with the server's answer to a changed 절전하지 않기.
  PcPowerState withAwake(bool value) => PcPowerState(
    supported: supported,
    actions: actions,
    wake: wake,
    wakeSender: wakeSender,
    wakeNetwork: wakeNetwork,
    awake: value,
  );

  /// Why 켜기 cannot work now, known before asking: no wake address, or
  /// nobody to send the signal, and then why nobody (the PC's Host is too
  /// old to name its network, has named none yet, or no desktop on that
  /// network is on). Null: ask the server.
  String? get wakeRefusal => !wake
      ? 'pc_wake_unavailable'
      : wakeSender != 'none'
      ? null
      : wakeNetwork == 'untold'
      ? 'pc_wake_host_old'
      : wakeNetwork == 'none'
      ? 'pc_wake_no_network'
      : 'pc_wake_no_sender';

  /// Said before 종료 of a PC that is on: nobody could start it from here
  /// afterwards.
  bool get noWayBack => wakeRefusal != null;

  /// Lenient like the other optional list fields: anything unexpected is
  /// [absent], so the PC simply shows no power actions.
  factory PcPowerState.fromJson(Object? data) {
    if (data is! Map ||
        data['protocol'] != pcPowerProtocol ||
        data['actions'] is! List ||
        data['wake'] is! bool) {
      return absent;
    }
    return PcPowerState(
      supported: true,
      actions: {
        for (final action in data['actions'] as List)
          if (const {'start', 'shutdown', 'reboot'}.contains(action))
            action as String,
      },
      wake: data['wake'] as bool,
      wakeSender:
          const {'server', 'host', 'none'}.contains(data['wakeSender'])
          ? data['wakeSender'] as String
          : null,
      wakeNetwork:
          const {'known', 'none', 'untold'}.contains(data['wakeNetwork'])
          ? data['wakeNetwork'] as String
          : null,
      awake: data['awake'] is bool ? data['awake'] as bool : null,
    );
  }
}

/// The fixed results a PC power task may end with besides OK (the PC
/// Host's refusals, the server's wake results, and windows_still_on: Windows
/// took a 종료 or 다시 시작 and the PC did not turn off); anything else is the
/// generic power failure.
const pcPowerTaskCodes = {
  'invalid_request',
  'shutdown_in_progress',
  'privilege_unavailable',
  'other_users_signed_in',
  'machine_locked',
  'shutdown_failed',
  'windows_still_on',
  'wake_timeout',
  'wake_send_failed',
};

/// [BrokerException.reason] of a machine_locked that this account may answer
/// with the same action by force (pc-power-force-v1).
const pcPowerForceOffered = 'can_force';

/// Why 켜기 did not bring the PC up, as the one short line of the help
/// dialog; null for any other code (the generic power message applies).
String? pcWakeFailure(String? code) => switch (code) {
  'pc_wake_unavailable' => l10n.serverHasntReceivedLocalPcs,
  'pc_wake_no_sender' => l10n.noDesktopOnNetworkSendsWake,
  'pc_wake_host_old' => l10n.localPcsHostTooOldWake,
  'pc_wake_no_network' => l10n.serverDoesntKnowLocalPcsNetwork,
  'wake_timeout' => l10n.wakeSignalWasSentBut,
  'wake_send_failed' => l10n.serverCouldntSendWakeSignal,
  _ => null,
};

/// What Wake-on-LAN needs, behind the help dialog's 자세히.
List<String> get pcWakeRequirements => [
  l10n.localPcMustConnectedBy,
  l10n.wakeLanMustBiosUefi,
  l10n.deviceManagerNetworkAdapterPower,
  l10n.localPcMustSameNetwork,
  l10n.installLatestHostLocalPc,
  l10n.keepAwakeHint,
];
