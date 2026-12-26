import 'dart:async';

import 'package:flutter/material.dart';

import '../data/session_activity.dart';
import 'app_theme.dart';
import 'app_toast.dart';
import '../l10n/l10n.dart';

String _countdown(Duration value) {
  // Round display only; the controller still owns the exact expiry instant.
  final seconds = value.isNegative ? 0 : (value.inMilliseconds + 999) ~/ 1000;
  final minutes = seconds ~/ 60;
  return '$minutes:${(seconds % 60).toString().padLeft(2, '0')}';
}

int _minutes(Duration value) {
  final minutes = (value.inMilliseconds + 59999) ~/ 60000;
  return minutes < 1 ? 1 : minutes;
}

/// Displays the controller's deadline; never creates activity or a timer.
class SessionIdleBadge extends StatelessWidget {
  const SessionIdleBadge({
    super.key,
    required this.activity,
    this.compact = false,
    this.flat = false,
    this.nameOnly = false,
    this.ink,
  });

  final SessionActivity activity;
  final bool compact;
  final bool flat;

  /// Its name beside a switch, where the time has no room; in the last minute
  /// the time instead.
  final bool nameOnly;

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
      final running = known && !off && left != null;
      final full = !known || (!off && left == null)
          ? l10n.checkingAutoSignOut
          : off
          ? l10n.autoSignOutOff
          : l10n.autoSignOut(_countdown(left!));
      final text = nameOnly && !warning
          ? l10n.autoSignOut2
          : !compact || !known || (!off && left == null)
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
          // Whole minutes for a screen reader: "29:32" is read like a time of
          // day, and with a label that changes every second Android never
          // finds the screen at rest (nothing there can be read then).
          label: running
              ? l10n.autoSignOutMinutes('${_minutes(left)}')
              : full,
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

/// The launcher's auto sign-out: its name, the time left and its switch, in
/// front of everybody at every size. (Behind 설정 nobody found it, and behind
/// the time alone nobody did either.) Only the launcher's controller can
/// change it; anywhere else this is the time alone.
class SessionIdleHeader extends StatelessWidget {
  const SessionIdleHeader({
    super.key,
    required this.activity,
    this.timed = true,
    this.touch = false,
    this.style,
    this.ink,
  });

  final SessionActivity activity;

  /// Without the time only where one row holds everything (a phone on its
  /// side): the name and the switch, which is what tells people about it.
  final bool timed;

  /// By finger or remote control all of it is one button, as wide as the
  /// place it is given: the words at one end, the switch at the other.
  final bool touch;

  /// The surrounding header's button style (Android brings its own).
  final ButtonStyle? style;
  final Color? ink;

  /// The switch as drawn here: it is made for a settings row, and as high as
  /// the text beside it asks for.
  static const switchHeight = 28.0, switchWidth = 44.0;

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
      final badge = Flexible(
        child: FittedBox(
          fit: BoxFit.scaleDown,
          child: SessionIdleBadge(
            activity: activity,
            compact: !timed,
            nameOnly: !timed,
            flat: true,
            ink: ink,
          ),
        ),
      );
      if (!activity.canChangeIdle) {
        return Row(
          mainAxisSize: touch ? MainAxisSize.max : MainAxisSize.min,
          children: [badge],
        );
      }
      final pending = activity.idleChangePending;
      final toggle = SizedBox(
        width: switchWidth,
        height: switchHeight,
        child: FittedBox(
          child: Switch(
            key: const Key('session-idle-switch'),
            value: activity.idleEnabled,
            onChanged: pending
                ? null
                : (value) => unawaited(_set(context, value)),
          ),
        ),
      );
      if (!touch) {
        return Row(
          mainAxisSize: MainAxisSize.min,
          children: [
            badge,
            MergeSemantics(
              child: Semantics(label: l10n.autoSignOut2, child: toggle),
            ),
          ],
        );
      }
      return MergeSemantics(
        child: Semantics(
          toggled: activity.idleEnabled,
          child: TextButton(
            key: const Key('session-idle-button'),
            onPressed: pending
                ? null
                : () => unawaited(_set(context, !activity.idleEnabled)),
            style: style,
            child: Row(
              mainAxisAlignment: MainAxisAlignment.spaceBetween,
              children: [
                badge,
                // The button around it takes the finger and the focus, and
                // tells a screen reader both the words and the state.
                IgnorePointer(
                  child: ExcludeFocus(child: ExcludeSemantics(child: toggle)),
                ),
              ],
            ),
          ),
        ),
      );
    },
  );
}
