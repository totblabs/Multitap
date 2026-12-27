import 'dart:async';

import 'package:flutter/services.dart';
import 'package:flutter/foundation.dart';

/// Finishes this app's Activity and removes its recent-app task, never a VM.
abstract final class AndroidApplication {
  static const channel = MethodChannel('multitap/android/application');

  /// The native activity sends only input class, never key text or device IDs.
  static bool hardwareNavigation = false;

  /// A touchpad moves Android's pointer now, not a mouse. Its events come as a
  /// mouse's either way (AndroidTouchpad.kt).
  static bool touchpad = false;

  /// Visibility, independent of the keyboard's occluding height (TV overlay IME).
  static final imeVisible = ValueNotifier<bool>(false);
  static final imeInsetVisible = ValueNotifier<bool>(false);
  static Future<void> close() => channel.invokeMethod<void>('close');

  /// A mouse's side Back (x1) or Forward (x2) from MainActivity, which sends
  /// them only while the desktop has this device's input.
  static final mouseSideButtons =
      StreamController<({String button, bool down})>.broadcast(sync: true);

  /// The native call's arguments; anything but a known button is dropped.
  static void mouseSideButton(Object? arguments) {
    if (arguments is! Map) return;
    final button = arguments['button'], down = arguments['down'];
    if ((button == 'x1' || button == 'x2') && down is bool) {
      mouseSideButtons.add((button: button as String, down: down));
    }
  }
}
