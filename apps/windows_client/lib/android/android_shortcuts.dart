import 'dart:convert';

import 'package:crypto/crypto.dart';
import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';

/// One desktop on the phone's own screen. The launcher app of the phone can
/// read [id], so it is neither the server's address nor the desktop's id.
@immutable
class HomeShortcut {
  const HomeShortcut({required this.id, required this.name});
  HomeShortcut.of(Uri origin, String desktopId, this.name)
    : id = sha256
          .convert(utf8.encode('home-shortcut|${origin.origin}|$desktopId'))
          .toString()
          .substring(0, 32);
  final String id, name;

  Map<String, String> toMap() => {'id': id, 'name': name};

  @override
  bool operator ==(Object other) =>
      other is HomeShortcut && other.id == id && other.name == name;

  @override
  int get hashCode => Object.hash(id, name);
}

/// home-shortcuts-v1 (AndroidShortcuts.kt): holding the app's icon names the
/// desktops used most, and one of them can stand on the home screen by itself.
/// Choosing one opens the app, and the desktop list then does what that
/// desktop's own button does. The choice waits for the sign-in, but not long:
/// a desktop would open that nobody thinks of any more.
class AndroidShortcuts extends ChangeNotifier {
  AndroidShortcuts([this._clock = DateTime.now]) {
    channel.setMethodCallHandler((call) async {
      if (call.method == 'chosen') _take(call.arguments);
    });
  }

  static const waits = Duration(minutes: 3);
  static const channel = MethodChannel('multitap/android/shortcuts');
  final DateTime Function() _clock;
  List<HomeShortcut>? _shown;
  String? _chosen;
  DateTime? _since;
  bool _canPin = false, _disposed = false;

  /// The phone's launcher takes shortcuts from an app.
  bool get canPin => _canPin;

  /// The shortcut chosen last, until [take].
  String? get waiting {
    final since = _since;
    return since == null || _clock().difference(since) >= waits
        ? null
        : _chosen;
  }

  /// Chosen before this app's own code ran (the shortcut started the app).
  Future<void> start() async {
    try {
      final now = await channel.invokeMethod<Object?>('start');
      if (_disposed || now is! Map) return;
      _canPin = now['canPin'] == true;
      _take(now['chosen']);
      notifyListeners();
    } catch (_) {
      // No native side (tests, an older engine): no shortcuts.
    }
  }

  void _take(Object? id) {
    if (_disposed || id is! String || id.isEmpty) return;
    _chosen = id;
    _since = _clock();
    notifyListeners();
  }

  void take() => _chosen = _since = null;

  /// The desktops in the order the icon names them (it has room for the
  /// first few); the rest keep the names of those on the home screen right.
  Future<void> show(List<HomeShortcut> desktops) async {
    if (_disposed || listEquals(desktops, _shown)) return;
    _shown = desktops;
    try {
      await channel.invokeMethod<void>('show', [
        for (final desktop in desktops) desktop.toMap(),
      ]);
    } catch (_) {
      // The icon then names what it did before; the next change is sent.
      _shown = null;
    }
  }

  /// Android asks the person where to put it. False: it cannot be asked.
  Future<bool> pin(HomeShortcut desktop) async {
    try {
      return await channel.invokeMethod<bool>('pin', desktop.toMap()) ?? false;
    } catch (_) {
      return false;
    }
  }

  @override
  void dispose() {
    _disposed = true;
    channel.setMethodCallHandler(null);
    super.dispose();
  }
}
