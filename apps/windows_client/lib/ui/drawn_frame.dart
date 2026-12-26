import 'dart:async';

import 'package:flutter/widgets.dart';

/// Waits for the frame that lays out what has just changed, but never for one
/// that is not coming: a window minimized before or during the wait draws none
/// until it is restored, and a window that has not drawn within [limit] is not
/// waited for either. True: the frame was drawn.
Future<bool> drawnFrame({Duration limit = const Duration(seconds: 2)}) async {
  final binding = WidgetsBinding.instance;
  if (!binding.framesEnabled) return false;
  final done = Completer<bool>();
  void end(bool drawn) {
    if (!done.isCompleted) done.complete(drawn);
  }

  final timer = Timer(limit, () => end(false));
  final hidden = AppLifecycleListener(onHide: () => end(false));
  unawaited(binding.endOfFrame.then((_) => end(true)));
  try {
    return await done.future;
  } finally {
    timer.cancel();
    hidden.dispose();
  }
}
