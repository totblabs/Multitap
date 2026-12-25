import 'dart:async';

import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';

/// file-drop-v1: files dragged from this PC over the window of a desktop. What
/// Windows shows beside the pointer at one place: whether they may be dropped
/// there, and the words ([text], in which `%1` is [name]).
@immutable
class FileDropAnswer {
  const FileDropAnswer.copy(this.text, this.name) : allowed = true;
  const FileDropAnswer.no([this.text = '']) : allowed = false, name = '';
  final bool allowed;
  final String text, name;
}

/// The view that shows a desktop. Places are physical pixels of the window's
/// view.
abstract interface class FileDropView {
  FileDropAnswer filesOver(Offset place);

  /// The user let go of the files: [token] names them for
  /// ClipboardSession.dropFiles (their paths stay native).
  void filesDropped(Offset place, int token);
}

/// Where the drags of this PC come from; one view at a time has them.
abstract interface class FileDropSource {
  void attach(FileDropView view);

  /// Nothing when another view has taken over meanwhile.
  void detach(FileDropView view);
}

/// The runner's `multitap/file-drop` channel (file_drop_target.h).
class NativeFileDrop implements FileDropSource {
  NativeFileDrop._();
  static final instance = NativeFileDrop._();
  static const channel = MethodChannel('multitap/file-drop');
  static bool get supported =>
      !kIsWeb && defaultTargetPlatform == TargetPlatform.windows;

  FileDropView? _view;

  @override
  void attach(FileDropView view) {
    _view = view;
    channel.setMethodCallHandler(_call);
    _watch(true);
  }

  @override
  void detach(FileDropView view) {
    if (!identical(_view, view)) return;
    _view = null;
    _watch(false);
  }

  void _watch(bool enabled) => unawaited(
    channel
        .invokeMethod<Object?>('watch', {'enabled': enabled})
        .catchError((Object _) => null),
  );

  Future<Object?> _call(MethodCall call) async {
    final view = _view, values = call.arguments;
    final x = values is Map ? values['x'] : null;
    final y = values is Map ? values['y'] : null;
    if (x is! int || y is! int) return null;
    final place = Offset(x.toDouble(), y.toDouble());
    switch (call.method) {
      case 'over':
        final answer = view?.filesOver(place) ?? const FileDropAnswer.no();
        return {
          'allowed': answer.allowed,
          'text': answer.text,
          'name': answer.name,
        };
      case 'drop':
        final token = (values as Map)['token'];
        if (token is int) view?.filesDropped(place, token);
    }
    return null;
  }
}
