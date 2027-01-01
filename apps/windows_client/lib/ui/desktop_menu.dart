import 'package:flutter/material.dart';

import '../models/desktop_machine.dart';
import '../models/desktop_organize.dart' show DesktopGroup;
import '../models/session_display_mode.dart';
import 'app_dialog.dart';
import 'app_menu.dart';
import 'app_theme.dart';
import 'korean_text.dart';
import '../l10n/l10n.dart';

/// The words for a client power action, as the ⏻ menu shows them
/// (Proxmox's 종료 / 정지; "정상 종료" reads as jargon).
String powerActionLabel(String action) => switch (action) {
  'start' => l10n.start,
  'reboot' || 'power-cycle' => l10n.restart,
  'stop' => l10n.stop,
  _ => l10n.shutDown,
};

/// Why 정지 alone is unavailable while 종료 is offered: the broker does not
/// report the stop permission (a broker without client stop).
/// Null when the shared power reason or the VM state explains it.
String? stopUnavailableReason(DesktopMachine m) => !m.canStop && m.canShutdown
    ? l10n.stopIsntAvailableServerYet
    : null;

/// Why the power waits for the display of [m] (null: it does not), by what
/// the broker says is done with it.
String? displayPowerReason(DesktopMachine m) => !m.display.busy
    ? null
    : switch (m.display.changing) {
        'monitors' => l10n.numberMonitorsChangingPowerAvailable,
        'console' => l10n.consoleOpeningClosingPowerAvailable,
        // A broker up to 1.2.117 refuses the power for as long as a Console
        // is open.
        null when m.consoleInUse => l10n.useConsole,
        _ => l10n.screenBeingSetUpPowerAvailable,
      };

/// The same of a power request that was not taken: [changing] is the reason
/// that came with the refusal.
String displayPowerRefusal(String? changing, String label) =>
    switch (changing) {
      'monitors' => l10n.numberMonitorsChangingSoRequest(label),
      'console' => l10n.consoleOpeningClosingTryAgain,
      _ => l10n.screenBeingSetUpTryAgain,
    };

/// What a person answered to the question before a power action.
enum PowerAnswer {
  /// 취소, Esc or a click beside the question: nothing is sent.
  no,

  /// The action alone.
  act,

  /// 켜고 연결: power on, then connect as soon as the desktop is ready.
  /// Agreed to in this question, so none follows when it is.
  actThenConnect,
}

/// The one question before 켜기, 종료, 다시 시작 or 정지.
/// 정지 cuts the power, so it asks in the danger tone and Enter stays on
/// 취소. [pc]: an approved PC (pc-power-v1), the same question about the PC.
/// [unreachable]: the desktop does not answer ([DesktopMachine.unreachable]),
/// so "save your work first" is not said; a 'power-cycle' also says that the
/// power may be cut. [connects]: this list can also connect to the desktop,
/// so 켜기 comes with 켜고 연결 beside it (its main button). [cutsOff]: whose
/// connection ends with it ([DesktopMachine.cutsOff]), said first.
/// [noWayBack]: once off, this PC cannot be started from the app
/// ([PcPowerState.noWayBack]), so 종료 says so and asks in the danger tone.
Future<PowerAnswer> confirmPowerAction(
  BuildContext context, {
  required String action,
  required String desktopId,
  required String name,
  bool pc = false,
  bool unreachable = false,
  bool connects = false,
  bool noWayBack = false,
  String? cutsOff,
}) async {
  final label = powerActionLabel(action);
  final stranded = noWayBack && action == 'shutdown';
  final noun = pc ? l10n.localPc2 : l10n.desktop3;
  if (action == 'start' && connects) {
    return await showDialog<PowerAnswer>(
          context: context,
          builder: (_) => _StartQuestion(
            desktopId: desktopId,
            title: l10n.start2(noun),
            name: name,
            message: pc
                ? l10n.startsLocalPcThenConnects
                : l10n.startsThenConnects,
          ),
        ) ??
        PowerAnswer.no;
  }
  final confirmed = await showAppConfirm(
    context,
    icon: switch (action) {
      'reboot' || 'power-cycle' => Icons.restart_alt_rounded,
      'stop' => Icons.power_off_rounded,
      _ => Icons.power_settings_new_rounded,
    },
    tone: action == 'stop' || stranded ? AppTone.danger : AppTone.accent,
    title: action == 'start' ? l10n.start2(noun) : l10n.the(noun, label),
    subtitle: name,
    message: [
      if (action != 'start' && cutsOff != null) cutsOff,
      if (stranded) l10n.offCannotStartFromApp,
      switch (action) {
        'start' when pc => l10n.startsLocalPcOverNetwork,
        'start' => l10n.youCanConnectOnceIts,
        // (Three lines at most on a phone, with the one above.)
        'stop' when cutsOff != null => l10n.cutsPowerRightAwayInUse,
        'stop' => l10n.cutsPowerRightAwayUnsaved,
        'power-cycle' when cutsOff != null => l10n.frozenWindowsPowerCutInUse,
        'power-cycle' => l10n.frozenWindowsPowerIsCutIfNeeded,
        'reboot' when unreachable => l10n.getsVirtualDisplayReadyUnsaved,
        'reboot' => l10n.saveAnyUnsavedWorkFirst,
        _ when stranded => l10n.saveAnyUnsavedWorkFirst,
        _ => l10n.asksWindowsShutDownNormally,
      },
    ].join('\n'),
    confirmLabel: label,
    confirmKey: Key('confirm-power-$action-$desktopId'),
    cancelKey: Key('cancel-power-$action-$desktopId'),
  );
  return confirmed ? PowerAnswer.act : PowerAnswer.no;
}

/// The second question, for a local PC whose Windows refused 종료 or 다시 시작
/// because it is locked (pc-power-force-v1): by force, its programs are
/// closed without asking. Danger tone, Enter stays on 취소. [noWayBack] as in
/// [confirmPowerAction].
Future<bool> confirmForcedPower(
  BuildContext context, {
  required String action,
  required String desktopId,
  required String name,
  bool noWayBack = false,
}) => showAppConfirm(
  context,
  icon: Icons.lock_rounded,
  tone: AppTone.danger,
  title: action == 'reboot' ? l10n.forceRestartAsk : l10n.forceShutDownAsk,
  subtitle: name,
  message: [
    l10n.lockedPcForceLosesWork,
    if (noWayBack && action == 'shutdown') l10n.offCannotStartFromApp,
  ].join('\n'),
  confirmLabel: action == 'reboot' ? l10n.forceRestart : l10n.forceShutDown,
  confirmKey: Key('confirm-force-$action-$desktopId'),
  cancelKey: Key('cancel-force-$action-$desktopId'),
);

/// 취소, 켜기 and 켜고 연결.
class _StartQuestion extends StatelessWidget {
  const _StartQuestion({
    required this.desktopId,
    required this.title,
    required this.name,
    required this.message,
  });
  final String desktopId, title, name, message;

  @override
  Widget build(BuildContext context) {
    final p = AppPalette.of(context);
    return AppDialog(
      icon: Icons.power_settings_new_rounded,
      title: title,
      subtitle: name,
      body: [AppDialog.message(context, message)],
      actions: [
        TextButton(
          key: Key('cancel-power-start-$desktopId'),
          onPressed: () => Navigator.pop(context, PowerAnswer.no),
          style: AppButtons.quiet(p),
          child: KeepAllText(l10n.cancel),
        ),
        OutlinedButton(
          key: Key('confirm-power-start-$desktopId'),
          onPressed: () => Navigator.pop(context, PowerAnswer.act),
          style: AppButtons.outlined(p),
          child: KeepAllText(l10n.start, maxLines: 1),
        ),
        FilledButton(
          key: Key('confirm-power-connect-$desktopId'),
          autofocus: true,
          onPressed: () => Navigator.pop(context, PowerAnswer.actThenConnect),
          style: AppButtons.filled(p),
          child: KeepAllText(l10n.startThenConnect, maxLines: 1),
        ),
      ],
    );
  }
}

/// Everything a launcher tile or list row can do for one desktop. A null
/// callback is an unavailable action; the reason strings explain why.
class DesktopActions {
  const DesktopActions({
    this.primary,
    this.stream,
    this.streamUnavailable,
    this.allMonitors = false,
    this.allMonitorsReason,
    this.localMonitors = 0,
    this.quality,
    this.showStart = false,
    this.start,
    this.reboot,
    this.shutdown,
    this.stop,
    this.stopReason,
    this.showPower = false,
    this.pcPower = false,
    this.powerReason,
    this.details,
    this.attention,
    this.cancel,
    this.menu = true,
    this.hostUpdate,
    this.console,
    this.consoleReason,
    this.favorite,
    this.toggleFavorite,
    this.addToHome,
    this.awake,
    this.toggleAwake,
    this.groups,
    this.group,
    this.setGroup,
    this.newGroup,
    this.newGroupReason,
    this.working,
    this.powerSince,
  });

  /// This account's groups in their order, where the broker keeps groups
  /// (null: no 그룹 row at all); [group] is the one this desktop is in.
  final List<DesktopGroup>? groups;
  final String? group;

  /// Puts the desktop in a group, or in none (null); null while a change is
  /// being sent.
  final ValueChanged<String?>? setGroup;

  /// 새 그룹…: asks for a name, makes the group and puts the desktop in it.
  /// Null with [newGroupReason] saying why (30 groups already).
  final VoidCallback? newGroup;
  final String? newGroupReason;

  /// What this client is doing for the desktop right now, as one sentence
  /// (opening its Console or its remote window, asking for a Host update):
  /// the tile's status shows it beside a moving mark until the work ends.
  /// Null: nothing of the kind.
  final String? working;

  /// When this client asked for the power task that is running, by its own
  /// clock: the main button counts the wait from it. Null for a task it did
  /// not start (no time is shown then).
  final DateTime? powerSince;

  /// The tile's default action: stream windowed, or power on
  /// and connect when the VM is off.
  final VoidCallback? primary;

  /// Streams (or powers on, then streams) in a chosen mode.
  final ValueChanged<SessionDisplayMode>? stream;
  final String? streamUnavailable;
  final bool allMonitors;
  final String? allMonitorsReason;
  final int localMonitors;
  final VoidCallback? quality;
  final bool showStart, showPower;

  /// An approved PC (pc-power-v1): 켜기 while it is offline, 종료 and 다시
  /// 시작 while its Host is online, and never 정지.
  final bool pcPower;

  /// 켜기, 다시 시작, 종료 (graceful shutdown) and 정지 (immediate
  /// power-off, Proxmox stop).
  final VoidCallback? start, reboot, shutdown, stop;

  /// Why the power actions are unavailable right now (tooltip on the greyed
  /// items); null when the VM state alone explains it.
  final String? powerReason;

  /// Why 정지 alone is unavailable, when [powerReason] does not say it.
  final String? stopReason;
  final VoidCallback? details;

  /// The fix behind the main button on a tile that needs attention (a
  /// refresh, or a restart for a restart-required state).
  final VoidCallback? attention;

  /// Stops an automatic power-on-then-connect.
  final VoidCallback? cancel;

  /// Whether the connection menu exists (not in the design demo).
  final bool menu;

  /// Any account the VM is assigned to, while the broker reports a newer
  /// Host that can be installed remotely now ("Host 업데이트 · 1.2.3 →
  /// 1.2.4"). Null lists no row at all: the Host version and update state
  /// are information in the readiness check instead.
  final VoidCallback? hostUpdate;
  final VoidCallback? console;

  /// Why 콘솔 cannot open now: its row stays, greyed, with this
  /// (Android); null with no [console] leaves the row out (Windows).
  final String? consoleReason;

  /// This desktop is a favourite; null where the broker has no favourites
  /// (the menu then lists no row). [toggleFavorite] flips it (optimistically).
  final bool? favorite;
  final VoidCallback? toggleFavorite;

  /// 홈 화면에 추가 (Android, android_shortcuts.dart): this desktop on the
  /// phone's own screen; null lists no row.
  final VoidCallback? addToHome;

  /// 절전하지 않기 of an approved PC that is on (host-awake-v1): whether its
  /// Host keeps it from going to sleep by itself; null lists no row (a PC
  /// that is off, a Host or a broker before it). [toggleAwake] flips it and
  /// is null while a change is being sent.
  final bool? awake;
  final VoidCallback? toggleAwake;
}

/// Which part of the tile menu a trigger opens. ▾ chooses how to connect, ⋯
/// manages the VM, ⏻ holds the power actions (on its own button, not in
/// ⋯), and a right click shows all three (one menu behind both buttons
/// would read as a duplicate).
enum DesktopMenuKind { connect, manage, power, all }

/// The tile menu in the shared menu geometry ([AppMenu]). Connect: streaming
/// modes, stream quality and the broker-supported emergency console. Manage:
/// an installable Host update, favourite and the readiness checklist. Power:
/// 켜기, 종료, 다시 시작 and, apart in red, 정지 (Proxmox's start / shutdown / reboot / stop; never
/// reset).
///
/// No virtual-monitor count here: connecting already prepares
/// one output for a window or full screen and two for 모든 모니터, and the
/// session toolbar keeps its own count control.
///
/// Android shows the same menu ([touch]), less the window modes
/// it does not have ([mode] null): 48 dp rows, and a greyed row says why
/// under its label (no hover on a phone).
class DesktopMenu extends StatefulWidget {
  const DesktopMenu({
    super.key,
    required this.machine,
    required this.actions,
    required this.mode,
    required this.controller,
    required this.child,
    this.kind = DesktopMenuKind.all,
    this.anchorRect,
    this.touch = false,
  });

  final DesktopMachine machine;
  final DesktopActions actions;

  /// The default connection mode; null: no window modes (Android).
  final SessionDisplayMode? mode;
  final MenuController controller;
  final Widget child;
  final DesktopMenuKind kind;
  final bool touch;

  /// The actual trigger in [child]'s local coordinates. The viewport flip must
  /// use this button, not the whole (potentially very tall) desktop card.
  final Rect? anchorRect;

  @override
  State<DesktopMenu> createState() => _DesktopMenuState();
}

class _DesktopMenuState extends State<DesktopMenu> {
  final _anchorFocus = FocusNode(
    debugLabel: 'Desktop menu anchor',
    skipTraversal: true,
  );
  FocusNode? _returnFocus;

  @override
  void dispose() {
    AppMenu.closed(widget.controller);
    _anchorFocus.dispose();
    super.dispose();
  }

  void _opened() {
    // MenuAnchor requests child focus before onOpen; Flutter applies that
    // request after this synchronous callback, so retain the prior focus.
    _returnFocus ??= FocusManager.instance.primaryFocus;
    AppMenu.opened(widget.controller);
  }

  void _closed() {
    final kind = widget.kind;
    AppMenu.closed(widget.controller);
    WidgetsBinding.instance.addPostFrameCallback((_) {
      // Switching between two controls of this card reopens in this frame.
      // Do not restore stale focus over the new menu or a dialog's focus.
      if (!mounted || widget.controller.isOpen || widget.kind != kind) {
        return;
      }
      final previous = _returnFocus;
      _returnFocus = null;
      if (_anchorFocus.hasFocus &&
          previous != null &&
          previous.context?.mounted == true &&
          previous.canRequestFocus) {
        previous.requestFocus();
      }
    });
  }

  @override
  Widget build(BuildContext context) {
    final machine = widget.machine,
        actions = widget.actions,
        mode = widget.mode;
    final controller = widget.controller,
        child = widget.child,
        kind = widget.kind,
        anchorRect = widget.anchorRect;
    final p = AppPalette.of(context);
    final id = machine.id;
    final touch = widget.touch;
    Widget item({
      required String key,
      required IconData icon,
      required Color color,
      required String label,
      VoidCallback? onPressed,
      String? note,
      Widget? trailing,
      String? semanticsLabel,
      String? disabledReason,
      bool danger = false,
    }) {
      final reason = onPressed == null ? disabledReason : null;
      // A destructive action reads red (the label too) while enabled.
      final red = !danger
          ? null
          : ButtonStyle(
              foregroundColor: WidgetStateProperty.resolveWith(
                (states) => states.contains(WidgetState.disabled)
                    ? p.muted.withValues(alpha: .55)
                    : p.red,
              ),
            );
      final button = MenuItemButton(
        key: Key(key),
        onPressed: onPressed,
        semanticsLabel: semanticsLabel,
        style: !touch
            ? (red ?? const ButtonStyle()).merge(
                MenuItemButton.styleFrom(
                  minimumSize: const Size(0, 40),
                  maximumSize: const Size(double.infinity, double.infinity),
                  padding: const EdgeInsets.symmetric(horizontal: 12),
                  textStyle: uiText(size: 13, weight: FontWeight.w500),
                ),
              )
            : (red ?? const ButtonStyle()).merge(
                MenuItemButton.styleFrom(
                  minimumSize: const Size(0, 48),
                  maximumSize: const Size(double.infinity, double.infinity),
                  padding: const EdgeInsets.symmetric(horizontal: 16),
                  textStyle: uiText(size: 14),
                ),
              ),
        leadingIcon: AppMenu.icon(
          p,
          icon,
          color: !touch && color == p.amber && note == null ? p.muted : color,
          enabled: onPressed != null,
        ),
        // Name the launcher's default in words. An explicit choice connects
        // only this attempt and never becomes the next launcher's default.
        trailingIcon: note == null
            ? trailing
            : KeepAllText(
                note,
                key: Key('$key-note'),
                style: uiText(size: 12, color: p.muted),
              ),
        // By finger the reason is read under the label, not hovered.
        child: touch && reason != null
            ? ConstrainedBox(
                constraints: const BoxConstraints(maxWidth: 240),
                child: Padding(
                  padding: const EdgeInsets.symmetric(vertical: 6),
                  child: Column(
                    crossAxisAlignment: CrossAxisAlignment.start,
                    mainAxisSize: MainAxisSize.min,
                    children: [
                      KeepAllText(label),
                      const SizedBox(height: 2),
                      KeepAllText(
                        reason,
                        key: Key('$key-reason'),
                        style: uiText(size: 12, height: 1.35, color: p.muted),
                      ),
                    ],
                  ),
                ),
              )
            : KeepAllText(label),
      );
      return !touch && reason != null
          ? Tooltip(message: reason, child: button)
          : button;
    }

    Widget divider() => Padding(
      padding: const EdgeInsets.symmetric(vertical: 4),
      child: Divider(height: 1, color: p.line),
    );

    final stream = actions.stream;
    final allReason = actions.localMonitors < 2
        ? l10n.pcNeeds2Monitors
        : actions.allMonitorsReason ?? l10n.desktopsHostDoesntSupportAll;

    final connect = <Widget>[
      // Android has no window modes: 스트리밍 설정 and 콘솔 only.
      if (mode != null) ...[
        item(
          key: 'stream-mode-windowed',
          icon: Icons.web_asset_rounded,
          color: p.amber,
          label: l10n.windowed,
          onPressed: stream == null
              ? null
              : () => stream(SessionDisplayMode.windowed),
          note: mode == SessionDisplayMode.windowed ? l10n.defaultLabel : null,
          disabledReason: actions.streamUnavailable,
        ),
        item(
          key: 'stream-mode-fullscreen',
          icon: Icons.fullscreen_rounded,
          color: p.amber,
          label: l10n.fullScreen,
          onPressed: stream == null
              ? null
              : () => stream(SessionDisplayMode.fullscreen),
          note: mode == SessionDisplayMode.fullscreen ? l10n.defaultLabel : null,
          disabledReason: actions.streamUnavailable,
        ),
        item(
          key: 'stream-mode-allMonitors',
          icon: Icons.view_column_rounded,
          color: p.amber,
          label: l10n.allMonitors,
          onPressed: stream == null || !actions.allMonitors
              ? null
              : () => stream(SessionDisplayMode.allMonitors),
          note: mode == SessionDisplayMode.allMonitors ? l10n.defaultLabel : null,
          disabledReason: stream == null
              ? actions.streamUnavailable
              : allReason,
        ),
      ],
      item(
        key: 'stream-settings-$id',
        icon: Icons.tune_rounded,
        color: p.amber,
        label: l10n.streamingSettings2,
        onPressed: actions.quality,
        disabledReason: actions.streamUnavailable,
      ),
      if (actions.console != null || actions.consoleReason != null) ...[
        divider(),
        item(
          key: 'emergency-console-$id',
          icon: Icons.settings_remote_outlined,
          color: p.amber,
          label: 'Console',
          onPressed: actions.console,
          disabledReason: actions.consoleReason,
        ),
      ],
    ];

    // 그룹: this account's groups (the current one checked), 그룹에서 빼기
    // while it is in one, and 새 그룹….
    final groups = actions.groups;
    final setGroup = actions.setGroup;
    final inGroup =
        groups != null && groups.any((group) => group.id == actions.group);
    final groupMenu = groups == null
        ? null
        : SubmenuButton(
            key: Key('group-menu-$id'),
            style: MenuItemButton.styleFrom(
              minimumSize: Size(0, touch ? 48 : 40),
              maximumSize: const Size(double.infinity, double.infinity),
              padding: EdgeInsets.symmetric(horizontal: touch ? 16 : 12),
              textStyle: touch
                  ? uiText(size: 14)
                  : uiText(size: 13, weight: FontWeight.w500),
            ),
            menuStyle: AppMenu.menuStyle(p, minWidth: 192),
            leadingIcon: AppMenu.icon(p, Icons.folder_outlined, color: p.blue),
            // A chevron, as the client's other "more" marks (no filled
            // triangle).
            trailingIcon: Icon(
              Icons.chevron_right_rounded,
              size: 18,
              color: p.muted,
            ),
            menuChildren: [
              for (final group in groups)
                item(
                  key: 'group-${group.id}-$id',
                  icon: group.id == actions.group
                      ? Icons.folder_rounded
                      : Icons.folder_outlined,
                  color: p.blue,
                  label: group.name,
                  // The current one only closes the menu.
                  onPressed: setGroup == null
                      ? null
                      : group.id == actions.group
                      ? () {}
                      : () => setGroup(group.id),
                  trailing: group.id == actions.group ? AppMenu.check(p) : null,
                  // The check is read out too.
                  semanticsLabel: group.id == actions.group
                      ? l10n.currentGroup(group.name)
                      : null,
                ),
              if (inGroup)
                item(
                  key: 'group-none-$id',
                  icon: Icons.folder_off_outlined,
                  color: p.muted,
                  label: l10n.removeFromGroup,
                  onPressed: setGroup == null ? null : () => setGroup(null),
                ),
              if (groups.isNotEmpty) divider(),
              item(
                key: 'group-new-$id',
                icon: Icons.create_new_folder_outlined,
                color: p.amber,
                label: l10n.newGroupEllipsis,
                onPressed: actions.newGroup,
                disabledReason: actions.newGroupReason,
              ),
            ],
            child: KeepAllText(l10n.group),
          );

    final manage = <Widget>[
      // No sound-card row: the card is added in Proxmox; the
      // tile's sound badge still opens the dialog.
      // Listed only while a newer Host can be installed now; a greyed
      // "최신 버전" row would read as a broken button.
      if (actions.hostUpdate != null) ...[
        item(
          key: 'host-update-$id',
          icon: Icons.system_update_alt_rounded,
          color: p.amber,
          label: machine.hostUpdate.menuLabel,
          onPressed: actions.hostUpdate,
        ),
        divider(),
      ],
      if (actions.favorite != null)
        item(
          key: 'favorite-$id',
          icon: actions.favorite!
              ? Icons.star_rounded
              : Icons.star_outline_rounded,
          color: p.amber,
          label: actions.favorite! ? l10n.removeFromFavorites : l10n.addFavorites,
          onPressed: actions.toggleFavorite,
        ),
      ?groupMenu,
      if (actions.addToHome != null)
        item(
          key: 'home-screen-$id',
          icon: Icons.add_to_home_screen_rounded,
          color: p.blue,
          label: l10n.addToHomeScreen,
          onPressed: actions.addToHome,
        ),
      item(
        key: 'details-$id',
        icon: Icons.fact_check_outlined,
        color: p.green,
        label: l10n.checkReadiness,
        onPressed: actions.details,
      ),
    ];

    final power = <Widget>[
      if (actions.showPower && actions.showStart)
        item(
          key: 'power-start-$id',
          icon: Icons.power_settings_new_rounded,
          color: p.green,
          label: l10n.start,
          onPressed: actions.start,
          disabledReason: actions.powerReason,
        ),
      // Proxmox's words: 종료 asks Windows to shut down, 정지
      // cuts the power at once and stands apart in red. An offline PC has
      // only 켜기; a PC never has 정지.
      if (actions.showPower && !(actions.pcPower && actions.showStart)) ...[
        item(
          key: 'power-shutdown-$id',
          icon: Icons.power_settings_new_rounded,
          color: p.amber,
          label: l10n.shutDown,
          onPressed: actions.shutdown,
          disabledReason: actions.powerReason,
        ),
        item(
          key: 'power-reboot-$id',
          icon: Icons.restart_alt_rounded,
          color: p.blue,
          label: l10n.restart,
          onPressed: actions.reboot,
          disabledReason: actions.powerReason,
        ),
        // A PC that is on: whether it may go to sleep by itself.
        if (actions.pcPower && actions.awake != null) ...[
          divider(),
          item(
            key: 'power-awake-$id',
            icon: actions.awake!
                ? Icons.bedtime_off_outlined
                : Icons.bedtime_outlined,
            color: p.amber,
            label: l10n.keepAwake,
            note: actions.awake! ? l10n.onLabel : null,
            onPressed: actions.toggleAwake,
          ),
        ],
        if (!actions.pcPower) ...[
          divider(),
          item(
            key: 'power-stop-$id',
            icon: Icons.power_off_rounded,
            color: p.red,
            label: l10n.stop,
            onPressed: actions.stop,
            disabledReason: actions.stopReason ?? actions.powerReason,
            danger: true,
          ),
        ],
      ],
    ];

    final popup = MenuAnchor(
      controller: controller,
      childFocusNode: anchorRect == null ? null : _anchorFocus,
      consumeOutsideTap: true,
      onOpen: _opened,
      onClose: _closed,
      style: AppMenu.menuStyle(
        p,
        minWidth: kind == DesktopMenuKind.power ? 168 : 216,
      ).copyWith(alignment: AlignmentDirectional.bottomStart),
      alignmentOffset: const Offset(0, 6),
      menuChildren: switch (kind) {
        DesktopMenuKind.connect => connect,
        DesktopMenuKind.manage => manage,
        DesktopMenuKind.power => power,
        // A right click shows everything, power included.
        DesktopMenuKind.all => [
          ...connect,
          divider(),
          ...manage,
          if (power.isNotEmpty) ...[divider(), ...power],
        ],
      },
      child: anchorRect == null
          ? child
          : Focus(
              focusNode: _anchorFocus,
              skipTraversal: true,
              includeSemantics: false,
              child: const SizedBox.expand(),
            ),
    );
    if (anchorRect == null) {
      return popup;
    }
    return Stack(
      fit: StackFit.passthrough,
      clipBehavior: Clip.none,
      children: [
        // Keep every original card control in the same menu tap region. A
        // switch from its footer to ⋯ is still one click; outside taps remain
        // consumed by MenuAnchor, and no invisible layer captures the button.
        TapRegion(groupId: controller, child: child),
        Positioned.fromRect(rect: anchorRect, child: popup),
      ],
    );
  }
}
