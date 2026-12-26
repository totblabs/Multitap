import 'dart:async';

import 'package:flutter/material.dart';

import '../data/session_activity.dart';
import 'app_menu.dart';
import 'app_theme.dart';
import 'app_toast.dart';
import 'workspace_header.dart';
import '../l10n/l10n.dart';

String _countdown(Duration value) {
  // Round display only; the controller still owns the exact expiry instant.
  final seconds = value.isNegative ? 0 : (value.inMilliseconds + 999) ~/ 1000;
  final minutes = seconds ~/ 60;
  return '$minutes:${(seconds % 60).toString().padLeft(2, '0')}';
}

/// Displays the controller's deadline; never creates activity or a timer.
class SessionIdleBadge extends StatelessWidget {
  const SessionIdleBadge({
    super.key,
    required this.activity,
    this.compact = false,
    this.flat = false,
    this.ink,
  });

  final SessionActivity activity;
  final bool compact;
  final bool flat;

  /// Another colour for the time, on a button that fills when it is focused.
  final Color? ink;

  @override
  Widget build(BuildContext context) => AnimatedBuilder(
    animation: activity,
    builder: (context, _) {
      if (activity.reason != null) return const SizedBox.shrink();
      final p = AppPalette.of(context);
      final left = activity.remaining;
      final known = activity.idleSupported;
      final off = known && !activity.idleEnabled;
      final warning = left != null && left <= const Duration(minutes: 1);
      final full = !known || (!off && left == null)
          ? l10n.checkingAutoSignOut
          : off
          ? l10n.autoSignOutOff
          : l10n.autoSignOut(_countdown(left!));
      final text = !compact || !known || (!off && left == null)
          ? full
          : off
          ? l10n.off
          : _countdown(left!);
      final color = ink ?? (warning ? p.amberInk : p.muted);
      return Tooltip(
        message: off
            ? l10n.youStaySignedWithoutInput
            : l10n.signsYouOutMultitapWhen,
        child: Semantics(
          label: full,
          // A changing second must not interrupt a screen reader every second.
          liveRegion: false,
          child: ExcludeSemantics(
            child: Container(
              key: const Key('session-idle-badge'),
              padding: EdgeInsets.symmetric(
                horizontal: compact ? 4 : 9,
                vertical: compact ? 4 : 6,
              ),
              decoration: BoxDecoration(
                color: warning ? p.amberSoft : flat ? Colors.transparent : p.quiet,
                borderRadius: BorderRadius.circular(9),
                border: flat && !warning
                    ? null
                    : Border.all(color: warning ? p.amberLine : p.tileLine),
              ),
              child: Row(
                mainAxisSize: MainAxisSize.min,
                children: [
                  Icon(
                    off ? Icons.timer_off_outlined : Icons.timer_outlined,
                    size: 16,
                    color: color,
                  ),
                  SizedBox(width: compact ? 4 : 6),
                  Flexible(
                    child: Text(
                      text,
                      style:
                          uiText(
                            size: 12,
                            weight: FontWeight.w600,
                            color: color,
                          ).copyWith(
                            fontFeatures: const [FontFeature.tabularFigures()],
                          ),
                    ),
                  ),
                ],
              ),
            ),
          ),
        ),
      );
    },
  );
}

/// The header's auto sign-out: its name, the time left and its switch, in
/// front of everybody (behind 설정 nobody found it). Where there is no room
/// for that ([wide] false: a narrow window, a phone) the time is a button
/// that opens the same switch under it. Only the launcher's controller can
/// change it; anywhere else this is the time alone.
class SessionIdleHeader extends StatelessWidget {
  const SessionIdleHeader({
    super.key,
    required this.activity,
    required this.wide,
    this.touch = false,
    this.style,
    this.ink,
  });

  final SessionActivity activity;
  final bool wide, touch;

  /// The surrounding header's button style (Android brings its own).
  final ButtonStyle? style;
  final Color? ink;

  Future<void> _open(BuildContext context) async {
    final box = context.findRenderObject() as RenderBox?;
    if (box == null || !box.hasSize) return;
    await Navigator.of(context).push(
      AnchoredPanelRoute<void>(
        anchor: box.localToGlobal(Offset.zero) & box.size,
        width: 300,
        label: l10n.autoSignOut2,
        builder: (_) => SingleChildScrollView(
          padding: const EdgeInsets.symmetric(vertical: 4),
          child: SessionIdleControl(activity: activity, touch: touch),
        ),
      ),
    );
  }

  Future<void> _set(BuildContext context, bool enabled) async {
    await activity.setIdleEnabled(enabled);
    final error = activity.idleChangeError;
    if (error == null || !context.mounted) return;
    showAppToast(context, error, kind: AppToastKind.failed);
  }

  @override
  Widget build(BuildContext context) => AnimatedBuilder(
    animation: activity,
    builder: (context, _) {
      if (activity.reason != null) return const SizedBox.shrink();
      final badge = SessionIdleBadge(
        activity: activity,
        compact: !wide,
        flat: true,
        ink: ink,
      );
      if (!activity.canChangeIdle) return badge;
      if (wide) {
        return Row(
          mainAxisSize: MainAxisSize.min,
          children: [
            badge,
            MergeSemantics(
              child: Semantics(
                label: l10n.autoSignOut2,
                // As high as the text beside it asks for; the switch itself
                // is made for a settings row.
                child: SizedBox(
                  height: 28,
                  child: FittedBox(
                    child: Switch(
                      key: const Key('session-idle-switch'),
                      value: activity.idleEnabled,
                      onChanged: activity.idleChangePending
                          ? null
                          : (value) => unawaited(_set(context, value)),
                    ),
                  ),
                ),
              ),
            ),
          ],
        );
      }
      return TextButton(
        key: const Key('session-idle-open'),
        onPressed: () => unawaited(_open(context)),
        style:
            style ??
            HeaderControl.quiet(AppPalette.of(context)).copyWith(
              maximumSize: const WidgetStatePropertyAll(Size.infinite),
            ),
        child: badge,
      );
    },
  );
}

/// The switch with its name and what it does now. Only the launcher
/// controller can offer a switch.
class SessionIdleControl extends StatelessWidget {
  const SessionIdleControl({
    super.key,
    required this.activity,
    this.touch = false,
  });

  final SessionActivity activity;
  final bool touch;

  @override
  Widget build(BuildContext context) => AnimatedBuilder(
    animation: activity,
    builder: (context, _) {
      final p = AppPalette.of(context);
      final pending = activity.idleChangePending;
      final canChange = activity.canChangeIdle;
      final error = activity.idleChangeError;
      final left = activity.remaining;
      final status = !activity.idleSupported
          ? l10n.cantCheckServerSetting
          : pending
          ? l10n.changingSetting
          : !activity.idleEnabled
          ? l10n.youStaySignedWithoutInput2
          : left == null
          ? l10n.checkingTimeLeft
          : l10n.withoutInputYoureSignedOut(_countdown(left));
      return Padding(
        key: const Key('session-idle-control'),
        padding: EdgeInsets.symmetric(horizontal: touch ? 12 : 10, vertical: 8),
        // A plain row of the settings window: no icon.
        child: Row(
          crossAxisAlignment: CrossAxisAlignment.start,
          children: [
            Expanded(
              child: Column(
                crossAxisAlignment: CrossAxisAlignment.start,
                children: [
                  Row(
                    children: [
                      Expanded(
                        child: Text(
                          l10n.autoSignOut2,
                          style: uiText(
                            size: touch ? 14 : 13,
                            weight: FontWeight.w600,
                            color: p.ink,
                          ),
                        ),
                      ),
                      if (canChange) ...[
                        const SizedBox(width: 6),
                        Semantics(
                          label: l10n.autoSignOut2,
                          child: Switch(
                            key: const Key('session-idle-switch'),
                            value: activity.idleEnabled,
                            onChanged: pending ? null : activity.setIdleEnabled,
                            materialTapTargetSize: touch
                                ? MaterialTapTargetSize.padded
                                : MaterialTapTargetSize.shrinkWrap,
                          ),
                        ),
                      ],
                    ],
                  ),
                  const SizedBox(height: 4),
                  Text(
                    status,
                    style: uiText(size: 12, color: p.muted, height: 1.45),
                  ),
                  if (canChange && !pending && error != null) ...[
                    const SizedBox(height: 4),
                    Text(
                      l10n.couldntChangeSettingTryAgain,
                      key: const Key('session-idle-error'),
                      style: uiText(size: 12, color: p.amberInk, height: 1.45),
                    ),
                  ],
                ],
              ),
            ),
          ],
        ),
      );
    },
  );
}
