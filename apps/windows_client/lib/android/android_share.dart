import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';

import '../data/clipboard_session.dart';
import '../l10n/l10n.dart';
import '../ui/clipboard_transfer_notice.dart' show middleEllipsize;
import '../ui/session_menu.dart' show SessionChrome;

/// What another app shared to this one, or what was picked for a desktop
/// (phone-share-v1). The files stay where they are, held natively under
/// [token] (AndroidShare.kt).
class SharedItems {
  const SharedItems({
    required this.token,
    required this.count,
    required this.name,
    this.pictures = false,
  });
  final int token, count;

  /// The first one's name, as it will be called on the desktop.
  final String name;

  /// Only pictures (no video, no document).
  final bool pictures;

  static SharedItems? of(Object? value) {
    if (value is! Map) return null;
    final token = value['token'], count = value['count'], name = value['name'];
    if (token is! int || count is! int || count < 1 || name is! String) {
      return null;
    }
    return SharedItems(
      token: token,
      count: count,
      name: name,
      pictures: value['pictures'] == true,
    );
  }

  /// "사진 3장", "파일 2개", or the name of the only file.
  String get label => pictures
      ? l10n.sharedPictures(count)
      : count == 1
      ? middleEllipsize(name, 20)
      : l10n.sharedFiles(count);
}

/// "공유하기 → Multitap" in another app, and 사진·동영상 보내기 here: what is
/// waiting for its place on a desktop. The person taps the place in the
/// session (AndroidRemoteView); the files then cross as files dropped there
/// (ClipboardSession.dropFiles). They wait until a desktop took them, until
/// something else is shared, or until they are put away.
class AndroidShare extends ChangeNotifier {
  AndroidShare([this._channel = const MethodChannel('multitap/share')]) {
    _channel.setMethodCallHandler(_event);
  }
  final MethodChannel _channel;
  SharedItems? _waiting;
  String? _note;
  bool _disposed = false;

  SharedItems? get waiting => _waiting;

  /// Shared before this app's own code ran (the share started the app).
  Future<void> start() async {
    try {
      _take(SharedItems.of(await _channel.invokeMethod<Object?>('waiting')));
      await _noted();
    } catch (_) {
      // No native side (tests, an older engine): nothing can be shared.
    }
  }

  /// What the native side has to say, once: it keeps it until it is asked.
  Future<void> _noted() async {
    final what = await _channel.invokeMethod<Object?>('note');
    if (_disposed) return;
    switch (what) {
      case 'text':
        _tell(l10n.sharedTextCopied);
      case 'too_many':
        _tell(l10n.sharedTooMany);
      case 'nothing':
        _tell(l10n.sharedNothing);
    }
  }

  Future<void> _event(MethodCall call) async {
    if (_disposed) return;
    switch (call.method) {
      case 'shared':
        _take(SharedItems.of(call.arguments));
      case 'noted':
        await _noted();
    }
  }

  void _take(SharedItems? items) {
    if (_disposed || items == null) return;
    if (items.token <= (_waiting?.token ?? 0)) return;
    _waiting = items;
    notifyListeners();
  }

  void _tell(String note) {
    _note = note;
    notifyListeners();
  }

  /// What to tell once, by whichever page is in front.
  String? takeNote() {
    final note = _note;
    _note = null;
    return note;
  }

  /// [token] arrived on a desktop, or is not to be sent.
  void discard(int token) {
    if (_waiting?.token != token) return;
    _waiting = null;
    unawaited(
      _channel
          .invokeMethod<void>('discard', {'token': token})
          .catchError((Object _) {}),
    );
    notifyListeners();
  }

  /// Android's own picker; what is picked waits like something shared.
  Future<void> pick() async {
    try {
      await _channel.invokeMethod<bool>('pick');
    } catch (_) {
      if (!_disposed) _tell(l10n.sharedNoPicker);
    }
  }

  @override
  void dispose() {
    _disposed = true;
    _channel.setMethodCallHandler(null);
    super.dispose();
  }
}

/// One line at the edge of the screen: what is shared, what to do with it and
/// a way out. Every part that acts is a 48 dp target.
class AndroidShareStrip extends StatelessWidget {
  const AndroidShareStrip({
    super.key,
    required this.label,
    this.icon,
    this.action,
    this.onAction,
    this.secondIcon,
    this.secondLabel,
    this.onSecond,
    this.onClose,
    this.closeLabel,
  });
  final String label;

  /// Null: it is under way (a spinner).
  final IconData? icon;
  final String? action, closeLabel;
  final VoidCallback? onAction, onClose;

  /// Another thing to do, as its icon only: the line has no room for its word.
  final IconData? secondIcon;
  final String? secondLabel;
  final VoidCallback? onSecond;

  static const height = 48.0;
  static const labelStyle = TextStyle(
    inherit: false,
    fontFamily: 'Pretendard',
    fontSize: 13,
    fontWeight: FontWeight.w600,
    fontFeatures: [FontFeature.tabularFigures()],
  );

  @override
  Widget build(BuildContext context) {
    final chrome = SessionChrome.of(context);
    return Material(
      color: chrome.surface.withValues(alpha: .96),
      shape: StadiumBorder(side: BorderSide(color: chrome.edge)),
      elevation: 3,
      child: ConstrainedBox(
        constraints: const BoxConstraints(minHeight: height, maxWidth: 420),
        child: Row(
          mainAxisSize: MainAxisSize.min,
          children: [
            const SizedBox(width: 16),
            if (icon == null)
              SizedBox.square(
                dimension: 14,
                child: CircularProgressIndicator(
                  strokeWidth: 2,
                  color: chrome.accent,
                ),
              )
            else
              Icon(icon, size: 18, color: chrome.icon),
            const SizedBox(width: 9),
            Flexible(
              child: Semantics(
                liveRegion: true,
                child: Text(
                  label,
                  maxLines: 1,
                  overflow: TextOverflow.ellipsis,
                  style: labelStyle.copyWith(color: chrome.ink),
                ),
              ),
            ),
            if (action != null)
              TextButton(
                key: const Key('android-share-action'),
                onPressed: onAction,
                style: TextButton.styleFrom(
                  foregroundColor: chrome.accent,
                  minimumSize: const Size(48, height),
                  padding: const EdgeInsets.symmetric(horizontal: 12),
                  textStyle: labelStyle,
                ),
                child: Text(action!, maxLines: 1),
              ),
            if (secondIcon != null)
              IconButton(
                key: const Key('android-share-second'),
                onPressed: onSecond,
                tooltip: secondLabel,
                constraints: const BoxConstraints.tightFor(
                  width: 48,
                  height: height,
                ),
                iconSize: 18,
                color: chrome.accent,
                icon: Icon(secondIcon),
              ),
            if (onClose != null)
              IconButton(
                key: const Key('android-share-close'),
                onPressed: onClose,
                tooltip: closeLabel ?? l10n.cancel,
                constraints: const BoxConstraints.tightFor(
                  width: 48,
                  height: height,
                ),
                iconSize: 18,
                color: chrome.muted,
                icon: const Icon(Icons.close_rounded),
              )
            else
              const SizedBox(width: 16),
          ],
        ),
      ),
    );
  }
}

/// How far the files are on their way to the desktop, or from it to this
/// device ([receiving], phone-save-v1); the way out ends it.
class AndroidShareSending extends StatefulWidget {
  const AndroidShareSending({
    super.key,
    required this.clipboard,
    this.receiving = false,
  });
  final ClipboardSession clipboard;
  final bool receiving;

  /// Files of this phone are on their way: put down and not answered yet, or
  /// still read by what took them.
  static bool active(ClipboardSession? clipboard) {
    if (clipboard == null || clipboard.closed) return false;
    if (clipboard.dropPending) return true;
    final progress = clipboard.userWaiting ? clipboard.progress : null;
    return progress != null && progress.sending && progress.format == 'tree';
  }

  @override
  State<AndroidShareSending> createState() => _AndroidShareSendingState();
}

class _AndroidShareSendingState extends State<AndroidShareSending> {
  Timer? _sample;
  int? _percent;
  bool _stoppable = false;

  @override
  void initState() {
    super.initState();
    _read();
    _sample = Timer.periodic(const Duration(milliseconds: 250), (_) {
      if (mounted && _read()) setState(() {});
    });
  }

  bool _read() {
    final progress = widget.clipboard.progress;
    final moving = progress != null && progress.sending != widget.receiving;
    final percent = moving && progress.total > 0
        ? (progress.transferred * 100 ~/ progress.total).clamp(0, 100)
        : null;
    final changed = percent != _percent || moving != _stoppable;
    _percent = percent;
    _stoppable = moving;
    return changed;
  }

  @override
  void dispose() {
    _sample?.cancel();
    super.dispose();
  }

  @override
  Widget build(BuildContext context) => AndroidShareStrip(
    key: widget.receiving
        ? const Key('android-save-running')
        : const Key('android-share-sending'),
    label: switch (_percent) {
      final percent? =>
        widget.receiving
            ? l10n.saveRunningPercent(percent)
            : l10n.sharedSendingPercent(percent),
      null => widget.receiving ? l10n.saveRunning : l10n.sharedSending,
    },
    onClose: _stoppable
        ? () => unawaited(
            widget.clipboard.cancelTransfer().catchError((Object _) {}),
          )
        : null,
    closeLabel: l10n.cancel,
  );
}
