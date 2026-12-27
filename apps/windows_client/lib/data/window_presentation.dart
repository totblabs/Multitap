import 'dart:async';

import 'package:flutter/foundation.dart';
import 'package:flutter/services.dart';

class WindowPresentation extends ChangeNotifier {
  static const _channel = MethodChannel('multitap/window');
  static final _events = const EventChannel('multitap/window/events')
      .receiveBroadcastStream();
  static int _next = 0, _active = 0;
  final int _lease = ++_next;
  StreamSubscription<dynamic>? _subscription;
  bool fullscreen = false;
  int displayRevision = 0;
  bool _disposed = false;

  /// The user maximized the window (button, caption double-click, Win+Up)
  /// while [maximizeToFullscreen] is on; the view decides to go fullscreen.
  VoidCallback? onMaximizeRequested;

  /// session-mode-v1: the user left full screen with the release key
  /// (Ctrl+Alt+Shift+F12), which the runner handles by itself. Not called
  /// when the window is restored because it closes or its view goes away.
  VoidCallback? onRestoredByUser;

  /// All monitors: the release key took the keyboard from the picture and left
  /// the window as it is, over both of them.
  VoidCallback? onKeyboardReleased;

  /// The user drags the window's border or caption (Windows' size/move
  /// loop); the remote view asks for the final size once it ends.
  bool sizeMoving = false;
  ValueChanged<bool>? onSizeMove;

  /// desktop-switch-v1: the desktop whose remote window comes after this one,
  /// or null while this is the only one open. Ctrl+Alt+Shift+Tab goes there
  /// (the runner does it by itself), and so does the bar in full screen.
  String? nextDesktop;

  /// That switch led to this window: its picture takes the keyboard.
  VoidCallback? onSwitchedTo;

  /// The launcher was asked to connect to this window's desktop: a window
  /// whose connection is over connects again. After [onSwitchedTo].
  VoidCallback? onConnectAsked;

  bool _maximizeOptIn = false;

  /// Remote views treat maximize as fullscreen, like remote desktop clients.
  Future<void> maximizeToFullscreen(bool enabled) async {
    if (_disposed || _active != _lease) return;
    _maximizeOptIn = enabled;
    try {
      await _channel.invokeMethod<void>('maximizeToFullscreen', enabled);
    } on MissingPluginException {
      // Widget tests/non-Windows previews have no native window.
    }
  }

  Future<void> enter({bool fullscreen = true, bool allMonitors = false}) async {
    _active = _lease;
    _subscription ??= _events.listen((event) {
      if (!_disposed && _active == _lease && event is bool) {
        this.fullscreen = event;
        notifyListeners();
      } else if (!_disposed &&
          _active == _lease &&
          event is Map &&
          event['type'] == 'displayLayoutChanged') {
        displayRevision++;
        notifyListeners();
      } else if (!_disposed &&
          _active == _lease &&
          event is Map &&
          event['type'] == 'maximizeRequested') {
        onMaximizeRequested?.call();
      } else if (!_disposed &&
          _active == _lease &&
          event is Map &&
          event['type'] == 'restoredByUser') {
        onRestoredByUser?.call();
      } else if (!_disposed &&
          _active == _lease &&
          event is Map &&
          event['type'] == 'keyboardReleased') {
        onKeyboardReleased?.call();
      } else if (!_disposed &&
          _active == _lease &&
          event is Map &&
          event['type'] == 'switchedTo') {
        onSwitchedTo?.call();
        if (event['connect'] == true) onConnectAsked?.call();
      } else if (!_disposed &&
          _active == _lease &&
          event is Map &&
          event['type'] == 'nextDesktop') {
        final name = event['name'];
        nextDesktop = name is String && name.isNotEmpty ? name : null;
        notifyListeners();
      } else if (!_disposed &&
          _active == _lease &&
          event is Map &&
          event['type'] == 'sizeMove' &&
          event['active'] is bool) {
        sizeMoving = event['active'] as bool;
        onSizeMove?.call(sizeMoving);
      }
    }, onError: (_) {});
    await set(fullscreen, allMonitors: allMonitors);
  }

  Future<void> set(bool value, {bool allMonitors = false}) async {
    if (_disposed || _active != _lease) return;
    try {
      final applied = allMonitors && value
          ? await _channel.invokeMethod<bool>('allMonitors', true)
          : await _channel.invokeMethod<bool>('fullscreen', value);
      if (!_disposed && _active == _lease) {
        fullscreen = applied ?? false;
        notifyListeners();
      }
    } on MissingPluginException {
      // Widget tests/non-Windows previews have no native window.
    }
  }

  /// Flashes the taskbar button until the window is in front (a document the
  /// VM printed waits for the person). No-op when it already is in front.
  Future<void> flash() async {
    if (_disposed || _active != _lease) return;
    try {
      await _channel.invokeMethod<void>('flash');
    } on MissingPluginException {
      // A preview has no native window.
    } on PlatformException {
      // Not worth more than a missing flash.
    }
  }

  /// The user is leaving this desktop: its window stays until the connection
  /// is cleaned up, and the way to the next desktop passes it by meanwhile.
  Future<void> leaving(bool value) async {
    if (_disposed || _active != _lease) return;
    try {
      await _channel.invokeMethod<void>('leaving', value);
    } on MissingPluginException {
      // A preview has no native window.
    } on PlatformException {
      // Closed already.
    }
  }

  /// This window's connection is over and only the user starts it again: from
  /// the launcher that is a connection to ask about ([SessionWindows.front]).
  Future<void> over(bool value) async {
    if (_disposed || _active != _lease) return;
    try {
      await _channel.invokeMethod<void>('over', value);
    } on MissingPluginException {
      // A preview has no native window.
    } on PlatformException {
      // Closed already.
    }
  }

  /// Goes to [nextDesktop]'s window.
  Future<void> goToNextDesktop() async {
    if (_disposed || _active != _lease) return;
    try {
      await _channel.invokeMethod<void>('nextDesktop');
    } on MissingPluginException {
      // A preview has no native window.
    } on PlatformException {
      // Not a remote window of its own.
    }
  }

  Future<void> minimize() async {
    if (_disposed || _active != _lease) return;
    try {
      await _channel.invokeMethod<void>('minimize');
    } on MissingPluginException {
      // A preview has no native window.
    }
  }

  @override
  void dispose() {
    _disposed = true;
    onMaximizeRequested = null;
    onRestoredByUser = null;
    onKeyboardReleased = null;
    onSwitchedTo = null;
    onSizeMove = null;
    unawaited(_subscription?.cancel());
    if (_active == _lease) {
      _active = 0;
      unawaited(
        _channel.invokeMethod<void>('restore').catchError((Object _) {}),
      );
      if (_maximizeOptIn) {
        unawaited(
          _channel
              .invokeMethod<void>('maximizeToFullscreen', false)
              .catchError((Object _) {}),
        );
      }
    }
    super.dispose();
  }
}
