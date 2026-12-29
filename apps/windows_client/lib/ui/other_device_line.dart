import 'package:flutter/material.dart';

import '../data/client_session_policy.dart' show OtherDevice;
import '../l10n/l10n.dart';
import 'app_dialog.dart';
import 'app_progress.dart';
import 'app_theme.dart';
import 'korean_text.dart';

/// both-devices-v1: one line above the desktops while the account is signed in
/// on its other device too, with the button that signs it out there. Name and
/// button are in sight at every size: a button that does not fit beside its
/// sentence goes below it.
class OtherDeviceLine extends StatelessWidget {
  const OtherDeviceLine({
    super.key,
    required this.device,
    required this.onSignOut,
    this.signingOut = false,
    this.touch = false,
    this.low = false,
    this.buttonStyle,
  });
  final OtherDevice device;

  /// Asks first ([confirmOtherDeviceSignOut]). Null: not now.
  final VoidCallback? onSignOut;

  /// The server's answer is awaited.
  final bool signingOut;

  /// For a finger: the button takes at least 48 px.
  final bool touch;

  /// A phone on its side: drawn 4 px lower at either edge than what the
  /// finger can press, so that the first desktop's 연결 stays on the screen.
  final bool low;

  /// The television's focus colours (AndroidTvFocus.style).
  final ButtonStyle Function(ButtonStyle base)? buttonStyle;

  /// Up to this width it spans the column, as on a phone; above it, it is as
  /// wide as what it says, or the button would stand far from its sentence.
  static const _spans = 480.0;

  @override
  Widget build(BuildContext context) {
    final p = AppPalette.of(context), pc = device == OtherDevice.pc;
    final base = AppButtons.quiet(p).copyWith(
      minimumSize: WidgetStatePropertyAll(
        Size(0, low ? 34 : touch ? 38 : 32),
      ),
      padding: const WidgetStatePropertyAll(
        EdgeInsets.symmetric(horizontal: 14, vertical: 6),
      ),
      textStyle: WidgetStatePropertyAll(
        uiText(size: 13, weight: FontWeight.w600),
      ),
      tapTargetSize: touch
          ? MaterialTapTargetSize.padded
          : MaterialTapTargetSize.shrinkWrap,
    );
    final sentence = signingOut
        ? IntrinsicWidth(
            child: AppBusyLine(
              l10n.signingOutNow,
              textKey: const Key('other-device-text'),
              color: p.ink,
            ),
          )
        : Row(
            mainAxisSize: MainAxisSize.min,
            children: [
              Icon(
                pc ? Icons.computer_rounded : Icons.smartphone_rounded,
                size: 18,
                color: p.muted,
              ),
              const SizedBox(width: 9),
              Flexible(
                child: KeepAllText(
                  pc ? l10n.alsoOnPc : l10n.alsoOnPhone,
                  key: const Key('other-device-text'),
                  style: uiText(size: 13, color: p.ink),
                ),
              ),
            ],
          );
    return LayoutBuilder(
      builder: (context, bounds) => Align(
        alignment: AlignmentDirectional.centerStart,
        heightFactor: 1,
        child: Semantics(
          key: const Key('other-device'),
          container: true,
          child: Stack(
            children: [
              Positioned.fill(
                top: low ? 4 : 0,
                bottom: low ? 4 : 0,
                child: DecoratedBox(
                  decoration: BoxDecoration(
                    color: p.tileGlass,
                    borderRadius: BorderRadius.circular(12),
                    border: Border.all(color: p.glassEdge),
                  ),
                ),
              ),
              Padding(
                padding: touch
                    ? const EdgeInsets.only(left: 14, right: 6)
                    : const EdgeInsets.fromLTRB(14, 6, 7, 6),
                child: OverflowBar(
                  alignment: bounds.maxWidth <= _spans
                      ? MainAxisAlignment.spaceBetween
                      : null,
                  overflowAlignment: OverflowBarAlignment.start,
                  spacing: 14,
                  children: [
                    Padding(
                      padding: const EdgeInsets.symmetric(vertical: 6),
                      child: sentence,
                    ),
                    TextButton(
                      key: const Key('other-device-sign-out'),
                      onPressed: signingOut ? null : onSignOut,
                      style: buttonStyle?.call(base) ?? base,
                      child: KeepAllText(
                        pc ? l10n.signOutPc : l10n.signOutPhone,
                      ),
                    ),
                  ],
                ),
              ),
            ],
          ),
        ),
      ),
    );
  }
}

/// The one question before the other device is signed out.
Future<bool> confirmOtherDeviceSignOut(
  BuildContext context,
  OtherDevice device,
) {
  final pc = device == OtherDevice.pc;
  return showAppConfirm(
    context,
    icon: Icons.logout_rounded,
    title: pc ? l10n.askSignOutPc : l10n.askSignOutPhone,
    message:
        '${pc ? l10n.pcScreensClose : l10n.phoneScreensClose}\n'
        '${l10n.desktopsRunningWorkStayAs}',
    confirmLabel: pc ? l10n.signOutPc : l10n.signOutPhone,
    dialogKey: const Key('other-device-question'),
    confirmKey: const Key('confirm-other-device-sign-out'),
  );
}

/// How it went, in one sentence.
String otherDeviceSignOutResult(OtherDevice device, {required bool done}) =>
    switch ((device, done)) {
      (OtherDevice.pc, true) => l10n.signedOutPc,
      (OtherDevice.pc, false) => l10n.couldntSignOutPc,
      (OtherDevice.phone, true) => l10n.signedOutPhone,
      (OtherDevice.phone, false) => l10n.couldntSignOutPhone,
    };
