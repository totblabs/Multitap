import 'package:flutter/gestures.dart';

import '../ui/trackpad_scroll.dart';
import 'android_screen.dart';

/// Android sends two-finger motion either as a pan or as scaled scroll
/// pixels. A keyboard cover can use either path, regardless of the selected
/// touchscreen mode. Keep fractional wheel units private to one axis/device.
class AndroidTrackpad {
  final _pan = TrackpadScroll();
  bool get panning => _pan.active;
  bool owns(PointerEvent event) => _pan.owns(event);
  int? _device;
  bool? _axis;
  Duration? _last;
  double _fraction = 0;

  void reset() {
    _pan.reset();
    _device = null;
    _axis = null;
    _last = null;
    _fraction = 0;
  }

  void start(PointerPanZoomStartEvent event) {
    reset();
    _pan.start(event);
  }

  void end(PointerPanZoomEndEvent event) => _pan.end(event);

  bool cancel(PointerCancelEvent event) => _pan.cancel(event);

  WheelStep? update(PointerPanZoomUpdateEvent event) => _pan.update(event);

  /// [notch]: the logical pixels Android scrolls here for one notch
  /// ([AndroidScreenDensity.wheel]). One notch is 120 units on the desktop.
  WheelStep? scroll(
    PointerScrollEvent event, {
    Offset notch = AndroidScreenDensity.androidWheel,
  }) {
    // Share axis selection and duplicate suppression with the Windows path.
    final axis = _pan.wheel(event)?.horizontal;
    if (axis == null) return null;
    final previous = _last;
    if (_device != event.device ||
        _axis != axis ||
        previous == null ||
        event.timeStamp < previous ||
        event.timeStamp - previous > const Duration(milliseconds: 250)) {
      _fraction = 0;
    }
    _device = event.device;
    _axis = axis;
    _last = event.timeStamp;
    // AndroidTouchProcessor negates both AXIS_HSCROLL and AXIS_VSCROLL.
    // Windows expects positive wheel values for right and up respectively.
    final notches = axis
        ? event.scrollDelta.dx / notch.dx
        : event.scrollDelta.dy / notch.dy;
    final units = (_fraction - notches * 120).clamp(-1200.0, 1200.0);
    final delta = units.round();
    _fraction = units - delta;
    return delta == 0 ? null : (delta: delta, horizontal: axis);
  }
}
