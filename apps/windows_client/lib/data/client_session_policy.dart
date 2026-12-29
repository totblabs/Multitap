import '../l10n/l10n.dart';

/// Additive login protocol for cooperating Windows peers, not device identity.
const pcSessionPolicyHeader = 'X-Multitap-Session-Policy';
const pcLoginIntentHeader = 'X-Multitap-Login-Intent';
const windowsPcSessionPolicy = 'windows-pc-v1';

/// The app names its platform ('android' or 'windows') when it signs in, for
/// the server's sign-in history and for the rule below. The Android app signs
/// in under the Windows app's policy above, so the server cannot tell them
/// apart otherwise. A label, not device identity.
const clientPlatformHeader = 'X-Multitap-Client-Platform';

/// both-devices-v1: one PC and one phone of an account stay signed in side by
/// side, two of a kind do not. The header says that this app can sign the
/// other one out ([OtherDevicesBrokerApi] in broker_api.dart). From an app
/// that does not say it the server takes a sign-in as before: it ends every
/// other one of the account, after the question.
const bothDevicesHeader = 'X-Multitap-Both-Devices';
const bothDevicesProtocol = 'v1';

/// What else the account is signed in on, as the server tells it: a phone
/// stands for a tablet and a television too, a PC for the browser Console.
enum OtherDevice {
  pc,
  phone;

  static OtherDevice? named(String value) =>
      values.where((device) => device.name == value).firstOrNull;
}

enum PcLoginIntent {
  interactive('interactive-v1'),
  confirmable('confirmable-v1'),
  recovery('recovery-v1');

  const PcLoginIntent(this.wire);
  final String wire;
}

String? pcLoginTerminalCode(String code, int status) =>
    ((code == 'pc_login_replaced' || code == 'session_idle_timeout') &&
            status == 401) ||
        ((code == 'pc_login_requires_interaction' ||
                code == 'session_reauthentication_required') &&
            status == 409)
    ? code
    : null;

String pcLoginTerminalMessage(String code) => switch (code) {
  'pc_login_replaced' => l10n.youSignedSomewhereElseSo,
  'session_idle_timeout' => l10n.youWereSignedOutAfter,
  'pc_login_requires_interaction' => l10n.useAnotherDeviceSignAgain,
  'session_reauthentication_required' => l10n.youWereSignedOutEnter,
  _ => l10n.signHasExpiredSignAgain,
};
