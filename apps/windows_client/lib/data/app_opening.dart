import 'package:flutter/services.dart';
import 'package:flutter/widgets.dart';

/// How long this run took from its start to its first screen, as the Windows
/// runner counted it. Told once, with the run's first records.
class AppOpening {
  AppOpening._();
  static int? _ms;
  static const _most = 3600000;

  static Future<void> load({
    MethodChannel channel = const MethodChannel('multitap/window'),
    Future<void>? firstFrame,
  }) async {
    // Before this frame the runner has nothing to answer.
    await (firstFrame ?? WidgetsBinding.instance.waitUntilFirstFrameRasterized);
    try {
      final value = await channel.invokeMethod<Object?>('openedMs');
      _ms = value is int && value >= 0 && value <= _most ? value : null;
    } on MissingPluginException {
      _ms = null;
    } on PlatformException {
      _ms = null;
    }
  }

  static int? take() {
    final ms = _ms;
    _ms = null;
    return ms;
  }

  @visibleForTesting
  static void debugSet(int? ms) => _ms = ms;
}
