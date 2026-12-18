import 'package:flutter/gestures.dart';

typedef WheelStep = ({int delta, bool horizontal});

/// A precision touchpad reports cumulative content translation. Convert the
/// total before differencing, keeping fractional motion across tiny updates.
/// A Windows wheel detent is 120 units, about three 16-dip lines of text.
class TrackpadScroll {
  TrackpadScroll({this.wheelMultiplier});

  /// The Windows engine's pixels per wheel notch (WindowsWheel.multiplier).
  /// Null: every wheel message is one notch.
  final int? wheelMultiplier;

  int? _pointer;
  int? _device;
  bool? _horizontal;
  bool _rejected = false;
  int _sent = 0;

  bool get active => _pointer != null;
  bool owns(PointerEvent event) =>
      _pointer == event.pointer && _device == event.device;

  void start(PointerPanZoomStartEvent event) {
    _pointer = event.pointer;
    _device = event.device;
    _horizontal = null;
    _rejected = false;
    _sent = 0;
  }

  void reset() {
    _pointer = null;
    _device = null;
  }

  void end(PointerPanZoomEndEvent event) {
    if (owns(event)) reset();
  }

  bool cancel(PointerCancelEvent event) {
    // Flutter's cancelPointer synthesizes a cancel with just the pointer id.
    final synthetic = event.device == 0 && event.kind == PointerDeviceKind.touch;
    if (_pointer != event.pointer || (!synthetic && !owns(event))) return false;
    reset();
    return true;
  }

  WheelStep? update(PointerPanZoomUpdateEvent event) {
    if (_rejected || !owns(event)) return null;
    final pan = event.pan;
    if (!pan.isFinite ||
        !event.scale.isFinite ||
        (event.scale - 1).abs() > .01 ||
        !event.rotation.isFinite ||
        event.rotation.abs() > .01) {
      // Keep the device until End so a second wheel signal from this same
      // pinch cannot move the desktop. A separate mouse remains usable.
      _rejected = true;
      return null;
    }
    if (_horizontal == null && pan.dx.abs() < 2 && pan.dy.abs() < 2) {
      return null;
    }
    final horizontal = _horizontal ??= pan.dx.abs() > pan.dy.abs();
    final distance = horizontal ? -pan.dx : pan.dy;
    final units = distance * 2.5;
    if (!units.isFinite) {
      _rejected = true;
      return null;
    }
    final total = units.round();
    final delta = (total - _sent).clamp(-12000, 12000).toInt();
    _sent = total;
    return delta == 0 ? null : (delta: delta, horizontal: horizontal);
  }

  /// A wheel message goes on at its own size: a fine wheel's 30-unit step is
  /// 30 units on the desktop, not a whole notch. The Windows engine made it
  /// units / 120 * [wheelMultiplier] pixels and Flutter divided those by the
  /// view's [devicePixelRatio]; both are undone. Without either, each message
  /// is one notch. Do not consume a separate mouse while a precision touchpad
  /// is active.
  WheelStep? wheel(PointerScrollEvent event, {double? devicePixelRatio}) {
    if (_device == event.device) return null;
    final offset = event.scrollDelta;
    if (!offset.isFinite || offset == Offset.zero) return null;
    final horizontal = offset.dx.abs() > offset.dy.abs();
    final direction = horizontal ? offset.dx : -offset.dy;
    final multiplier = wheelMultiplier;
    final ratio = devicePixelRatio;
    if (multiplier == null ||
        multiplier < 1 ||
        ratio == null ||
        !ratio.isFinite ||
        ratio <= 0) {
      return (delta: direction > 0 ? 120 : -120, horizontal: horizontal);
    }
    final units = direction * ratio * 120 / multiplier;
    final delta = units.clamp(-12000.0, 12000.0).round();
    return delta == 0 ? null : (delta: delta, horizontal: horizontal);
  }
}
