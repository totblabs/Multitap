import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import '../data/clipboard_session.dart';
import '../data/native_clipboard.dart' show ClipboardSaved;
import '../l10n/l10n.dart';
import '../ui/clipboard_transfer_notice.dart' show middleEllipsize;
import 'android_share.dart';

/// 복사한 파일 받기 (phone-save-v1): what was copied on the desktop goes to
/// this device's downloads (AndroidSaves.kt) when the person asks for it. One
/// at a time; the view shows [strip] while it runs and for a while after.
class AndroidSave extends ChangeNotifier {
  AndroidSave(this._tell, {this.stays = const Duration(seconds: 12)});

  /// Shows a line of text in the view.
  final void Function(String message) _tell;

  /// How long what was saved is offered for opening.
  final Duration stays;
  ClipboardSession? _clipboard;
  ClipboardSaved? _saved;
  Timer? _hide;
  bool _running = false, _disposed = false;

  bool get running => _running;

  Future<void> start(ClipboardSession clipboard) async {
    if (_running || _disposed) return;
    _clear();
    _clipboard = clipboard;
    _running = true;
    notifyListeners();
    final result = await clipboard.saveCopied();
    if (_disposed) return;
    _running = false;
    if (result.saved > 0) {
      _saved = result;
      _hide = Timer(stays, dismiss);
    }
    final failure = result.failure;
    if (failure != null && failure != 'clipboard_cancelled') {
      _tell(clipboard.savedFailure(failure));
    }
    notifyListeners();
  }

  void _clear() {
    _hide?.cancel();
    _hide = null;
    _saved = null;
  }

  void dismiss() {
    if (_disposed || _saved == null) return;
    _clear();
    notifyListeners();
  }

  Future<void> _open({bool share = false}) async {
    final clipboard = _clipboard;
    if (clipboard == null) return;
    // The other app is in front now; coming back, the way to it is still here.
    _hide?.cancel();
    _hide = Timer(stays, dismiss);
    try {
      await clipboard.openSaved(share: share);
    } on PlatformException {
      if (!_disposed) _tell(l10n.saveNoApp);
    }
  }

  /// "보고서.pdf 저장함", "파일 3개 저장함", "파일 3개 중 2개 저장함".
  static String label(ClipboardSaved saved) {
    final name = saved.name;
    if (saved.saved < saved.total) {
      return l10n.savePartly(saved.saved, saved.total);
    }
    return name != null && (saved.total == 1 || saved.folder)
        ? l10n.saveDone(middleEllipsize(name, 14))
        : l10n.saveDoneFiles(saved.saved);
  }

  /// The line at the top of the picture; null for none.
  Widget? strip() {
    final clipboard = _clipboard, saved = _saved;
    if (_running && clipboard != null) {
      return AndroidShareSending(
        key: ObjectKey(clipboard),
        clipboard: clipboard,
        receiving: true,
      );
    }
    if (saved == null) return null;
    return AndroidShareStrip(
      key: const Key('android-save-done'),
      icon: Icons.download_done_rounded,
      label: label(saved),
      action: l10n.open,
      onAction: () => unawaited(_open()),
      secondIcon: saved.shareable ? Icons.share_rounded : null,
      secondLabel: l10n.share,
      onSecond: () => unawaited(_open(share: true)),
      onClose: dismiss,
      closeLabel: l10n.close,
    );
  }

  @override
  void dispose() {
    _disposed = true;
    _hide?.cancel();
    super.dispose();
  }
}
