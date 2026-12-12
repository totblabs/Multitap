import 'package:flutter/widgets.dart';

import '../data/clipboard_session.dart';
import '../data/remote_session.dart';
import '../l10n/l10n.dart';

/// One per view. A retry replaces the clipboard, but the loss and recovery
/// belong to the same streaming session. A permanent stop belongs to the
/// individual clipboard that failed.
class ClipboardNotices {
  WeakReference<RemoteSession>? _lost;
  WeakReference<ClipboardSession>? _stopped;

  void watch(
    RemoteSession? Function() current,
    void Function(String message, Duration duration, bool restored) show,
  ) {
    final session = current();
    final clipboard = session?.clipboard;
    if (session == null || session.closed || clipboard == null) return;

    void announce(String message, {bool restored = false}) {
      WidgetsBinding.instance.addPostFrameCallback((_) {
        if (session.closed || !identical(session, current())) return;
        show(message, Duration(seconds: restored ? 4 : 6), restored);
      });
    }

    final paste = clipboard.takePasteNotice();
    if (paste != null) announce(paste);
    if (session.resuming) return;

    final announced = identical(_lost?.target, session);
    if (session.clipboardLost && !announced) {
      _lost = WeakReference(session);
      announce(l10n.reconnectingClipboard);
    } else if (!session.clipboardLost && announced) {
      _lost = null;
      if (clipboard.ready && !clipboard.closed) {
        announce(l10n.clipboardConnectedAgain, restored: true);
      }
    }

    if (clipboard.closed &&
        clipboard.error != null &&
        clipboard.error != 'clipboard_session_closed' &&
        !clipboard.canReconnect &&
        !session.clipboardRecovering &&
        !identical(_stopped?.target, clipboard)) {
      _stopped = WeakReference(clipboard);
      announce(clipboardStopNotice(clipboard.error, clipboard.status));
    }
  }
}
