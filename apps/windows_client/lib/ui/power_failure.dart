import '../data/broker_api.dart' show BrokerException, powerTaskFailure;
import '../l10n/l10n.dart';
import '../models/desktop_machine.dart';
import '../models/pc_power.dart' show pcPowerTaskCodes;

/// A 켜기, 종료, 다시 시작 or 정지 of this account that did not work, as its
/// desktop says it until the next one. It ends long after the press, when the
/// person may be looking elsewhere, and a notice of it is soon gone; the
/// broker keeps the task with the reason it ended for.
class PowerFailure {
  const PowerFailure._(this.headline, this.reason);

  /// Which of them did not work, on one line.
  final String headline;

  /// Why, in the words of the notice; where those only say that it failed,
  /// in Proxmox's own.
  final String reason;

  /// Null while nothing failed, and once [m] is no longer as the failure left
  /// it: on or off after all, or started or used by this account since.
  static PowerFailure? of(DesktopMachine m) {
    final at = m.powerTaskAt, exit = m.powerExitStatus;
    bool since(DateTime? time) =>
        at != null && time != null && time.isAfter(at);
    if (m.powerBusy ||
        m.powerTaskStatus != 'stopped' ||
        exit == 'OK' ||
        since(m.organize.lastUsedAt) ||
        since(m.resources.startedAt)) {
      return null;
    }
    final pc = m.kind == MachineKind.pc;
    final code = pc && pcPowerTaskCodes.contains(exit)
        ? exit!
        : powerTaskFailure(exit);
    final on = m.resourcesRunning;
    final off = !pc && m.powerState == 'stopped' && !m.powerStale;
    final headline = switch (m.powerAction) {
      // A PC that did not wake said so in a window of its own
      // (showPcWakeHelp); whether it was on since then is not told here.
      'start' when off => l10n.powerStartFailed,
      'shutdown' when on => l10n.powerShutdownFailed,
      'stop' when on => l10n.powerStopFailed,
      // Where Windows did not shut down it was left on.
      'reboot' when on || off && code != 'power_windows_still_on' =>
        l10n.powerRestartFailed,
      _ => null,
    };
    if (headline == null) return null;
    if (code != 'power_task_failed') {
      return PowerFailure._(
        headline,
        [
          BrokerException(code).message,
          // The last resort: more than a notice on a phone has room for.
          if (code == 'windows_still_on') l10n.localPcHoldPowerButton,
        ].join('\n'),
      );
    }
    // Proxmox names the lock or the missing disk an administrator looks for.
    // The server's own word for a request it did not get through says nothing.
    final said = pc || exit == 'request_rejected' ? null : exit;
    return PowerFailure._(
      headline,
      [
        headline,
        l10n.tellAdministratorIfItKeeps,
        if (said != null) 'Proxmox: $said',
      ].join('\n'),
    );
  }
}
