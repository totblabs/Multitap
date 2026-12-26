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
  /// ClipboardSession.dropFiles (their paths stay native). [from] is the name
  /// of the other desktop whose window they were dragged out of
  /// (desktop-drag-v1): its session is asked for them as this desktop reads
  /// them.
  void filesDropped(Offset place, int token, {String? from});
}

/// file-drag-v1, the other way round: files dragged out of the picture into another program of this PC. Told to a view that is this too.
abstract interface class FileDragView {
  /// While a press that [FileDragSource.arm] announced is held: the pointer went over another program's window or another desktop's, or
  /// came back.
  void pointerOutside(bool outside);

  /// The drag that [FileDragSource.drag] began is over: `dropped`, `back` or `cancelled`.
  void dragEnded(String owner, String offerId, String result);
}

/// What the runner does for [FileDragView] (drag_out.h).
abstract interface class FileDragSource {
  /// The left button went down in the picture.
  void arm();
  void disarm();

  /// The press goes on as a drag of the files kept as [offerId] by [owner] (ClipboardDragBridge.keepDrag): `started`, or why not:
  /// `back` (the pointer is in the app again), `cancelled` (the button is up) or `held` (it is still down).
  Future<String> drag(String owner, String offerId);
}

/// Where the drags of this PC come from; one view at a time has them.
abstract interface class FileDropSource {
  void attach(FileDropView view);

  /// Nothing when another view has taken over meanwhile.
  void detach(FileDropView view);
}

/// The runner's `multitap/file-drop` channel (file_drop_target.h).
class NativeFileDrop implements FileDropSource, FileDragSource {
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

  void _watch(bool enabled) => _tell('watch', {'enabled': enabled});
  void _tell(String method, [Object? values]) => unawaited(
    channel
        .invokeMethod<Object?>(method, values)
        .catchError((Object _) => null),
  );

  @override
  void arm() => _tell('arm');
  @override
  void disarm() => _tell('disarm');
  @override
  Future<String> drag(String owner, String offerId) async {
    try {
      final said = await channel.invokeMethod<Object?>('drag', {
        'owner': owner,
        'offerId': offerId,
      });
      return said is String ? said : 'cancelled';
    } catch (_) {
      return 'cancelled';
    }
  }

  Future<Object?> _call(MethodCall call) async {
    final view = _view, values = call.arguments;
    if (view is FileDragView && values is Map) {
      final drags = view as FileDragView;
      if (values case {'outside': final bool outside}
          when call.method == 'outside') {
        drags.pointerOutside(outside);
        return null;
      }
      if (values case {
        'owner': final String owner,
        'offerId': final String offer,
        'result': final String result,
      } when call.method == 'dragEnded') {
        drags.dragEnded(owner, offer, result);
        return null;
      }
    }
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
        final token = (values as Map)['token'], from = values['from'];
        if (token is int) {
          view?.filesDropped(place, token, from: from is String ? from : null);
        }
    }
    return null;
  }
}
