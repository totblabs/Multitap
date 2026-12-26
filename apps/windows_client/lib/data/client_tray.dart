import 'dart:async';

import 'package:flutter/services.dart';
import '../l10n/l10n.dart';
import '../models/desktop_machine.dart';
import 'session_windows.dart';

/// The words of the client's notification-area notices (balloons).
class TrayNotices {
  const TrayNotices._();

  /// Shown once, the first time the window rests in the tray.
  static String get runsInTray =>
      l10n.multitapKeepsRunningTrayClose;

  /// Shown only while the window rests in the tray and the sign-in lapsed and
  /// needs the password; a click on the balloon brings the window back.
  static String get signInLapsed => l10n.signExpiredClickSignAgain;
}

/// The client's hand-off to the Windows notification area.
///
/// Closing the main window (X, Alt+F4) rests the client in the tray instead of
/// ending it; the native side hides the window and tells the app here. The tray
/// icon, its menu and the 완전 종료 command live natively; the app only learns
/// that the window went to the tray (for the one-time notice), can raise a
/// balloon, and asks whether remote windows are open.
abstract class ClientTray {
  factory ClientTray.windows() = NativeClientTray;

  /// [onHidden] runs each time the window has just gone to the tray.
  void attach(Future<void> Function() onHidden);

  /// A balloon from the tray icon. Shown only while the window rests in the
  /// tray; returns whether it was shown.
  Future<bool> balloon(String text);

  /// Whether remote session windows are open (exiting would end them).
  Future<bool> hasRemoteSessions();

  void dispose();
}

/// One desktop in the tray icon's menu. [key] is its remote window's key: the
/// menu marks a desktop whose window is open, and choosing it brings that
/// window to the front without asking the app.
class TrayDesktop {
  const TrayDesktop({required this.id, required this.key, required this.name});
  final String id, key, name;

  Map<String, Object> toMap() => {'id': id, 'key': key, 'name': name};

  @override
  bool operator ==(Object other) =>
      other is TrayDesktop &&
      other.id == id &&
      other.key == key &&
      other.name == name;

  @override
  int get hashCode => Object.hash(id, key, name);
}

/// tray-desktops-v1: the tray icon's menu names the desktops of the signed-in
/// account, so a connection starts there while the window rests.
abstract interface class TrayDesktops {
  /// [onChosen] runs with the id of a desktop chosen in the menu, once the
  /// app's window is back on screen.
  void attachDesktops(void Function(String desktopId) onChosen);

  /// Replaces the menu's desktops; none while nobody is signed in.
  Future<void> showDesktops(List<TrayDesktop> desktops);
}

/// As many desktops as the menu names (client_tray.h kMaxMenuDesktops).
const trayDesktopLimit = 8;

/// The desktops the menu names (and an Android phone's app icon,
/// android_shortcuts.dart): favourites as the list has them, then the ones
/// used last, then the rest of the list. Never the PC the app runs on, nor a
/// PC nobody approved: neither can be connected to.
List<TrayDesktop> trayDesktopsOf(
  Iterable<DesktopMachine> machines,
  Uri origin, {
  int limit = trayDesktopLimit,
}) {
  final all = [
    for (final machine in machines)
      if (!machine.samePc &&
          (machine.kind != MachineKind.pc || machine.localPcApproved) &&
          machine.name.trim().isNotEmpty)
        machine,
  ];
  final place = {for (final (index, machine) in all.indexed) machine: index};
  int byUse(DesktopMachine a, DesktopMachine b) {
    final first = a.organize.lastUsedAt, second = b.organize.lastUsedAt;
    if (first != null && second != null && first != second) {
      return second.compareTo(first);
    }
    if ((first == null) != (second == null)) return first == null ? 1 : -1;
    return place[a]!.compareTo(place[b]!);
  }

  final rest = [
    for (final machine in all)
      if (!machine.organize.favorite) machine,
  ]..sort(byUse);
  return [
    for (final machine in [
      ...all.where((machine) => machine.organize.favorite),
      ...rest,
    ].take(limit))
      TrayDesktop(
        id: machine.id,
        key: SessionWindows.keyOf(origin, machine.id),
        name: machine.name.trim(),
      ),
  ];
}

class NativeClientTray implements ClientTray, TrayDesktops {
  static const _channel = MethodChannel('multitap/tray');
  static const _window = MethodChannel('multitap/window');
  static int _next = 0, _active = 0;
  final int _lease = ++_next;
  bool _disposed = false;
  void Function(String desktopId)? _onChosen;

  @override
  void attachDesktops(void Function(String desktopId) onChosen) =>
      _onChosen = onChosen;

  @override
  Future<void> showDesktops(List<TrayDesktop> desktops) async {
    if (_disposed || _active != _lease) return;
    try {
      await _channel.invokeMethod<void>('desktops', [
        for (final desktop in desktops.take(trayDesktopLimit)) desktop.toMap(),
      ]);
    } on PlatformException {
      // The menu then holds none: 열기 is still there.
    } on MissingPluginException {
      // No tray icon in this window.
    }
  }

  @override
  void attach(Future<void> Function() onHidden) {
    _active = _lease;
    _channel.setMethodCallHandler((call) async {
      if (_disposed || _active != _lease) return;
      if (call.method == 'hidden') await onHidden();
      if (call.method == 'desktop') {
        final id = call.arguments;
        if (id is String && id.isNotEmpty) _onChosen?.call(id);
      }
    });
  }

  @override
  Future<bool> balloon(String text) async {
    if (_disposed || _active != _lease) return false;
    try {
      return await _channel.invokeMethod<bool>('balloon', {
            'title': 'Multitap',
            'text': text,
          }) ??
          false;
    } on PlatformException {
      return false;
    } on MissingPluginException {
      return false;
    }
  }

  @override
  Future<bool> hasRemoteSessions() async {
    try {
      return await _window.invokeMethod<bool>('hasSessionWindows') ?? false;
    } on PlatformException {
      return false;
    } on MissingPluginException {
      return false;
    }
  }

  @override
  void dispose() {
    if (_disposed) return;
    if (_active == _lease) {
      _active = 0;
      _channel.setMethodCallHandler(null);
    }
    _disposed = true;
  }
}
