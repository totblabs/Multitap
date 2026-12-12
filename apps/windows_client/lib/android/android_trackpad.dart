import 'package:flutter/gestures.dart';

import '../ui/trackpad_scroll.dart';

/// Android sends two-finger motion either as a pan or as scaled scroll
/// pixels. A keyboard cover can use either path, regardless of the selected
/// touchscreen mode. Keep fractional wheel units private to one axis/device.
class AndroidTrackpad {
  final _pan = TrackpadScroll();
  ({int device, int pointer})? _gesture;

  bool get panning => _gesture != null;
  bool owns(PointerEvent event) =>
      _gesture == (device: event.device, pointer: event.pointer);
  int? _device;
  bool? _axis;
  Duration? _last;
  double _fraction = 0;

  void reset() {
    _gesture = null;
    _pan.reset();
    _device = null;
    _axis = null;
    _last = null;
    _fraction = 0;
  }

  void start(PointerPanZoomStartEvent event) {
    reset();
    _gesture = (device: event.device, pointer: event.pointer);
    _pan.start(event);
  }

  void end(PointerPanZoomEndEvent event) {
    if (!owns(event)) return;
    _gesture = null;
    _pan.end(event);
  }

  WheelStep? update(PointerPanZoomUpdateEvent event) => _pan.update(event);

  WheelStep? scroll(PointerScrollEvent event) {
    // Share axis selection and duplicate suppression with the Windows
    // path. Preserve Android's existing three wheel units per logical pixel.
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
    final pixels = axis ? event.scrollDelta.dx : event.scrollDelta.dy;
    final units = (_fraction - pixels * 3).clamp(-1200.0, 1200.0);
    final delta = units.round();
    _fraction = units - delta;
    return delta == 0 ? null : (delta: delta, horizontal: axis);
  }
}
