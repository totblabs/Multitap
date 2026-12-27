import 'dart:async';

import 'package:flutter/gestures.dart';
import 'package:flutter/services.dart';

/// A basic absolute mouse fallback, not pressure, Windows Ink or an eraser.
/// The outer view owns authorization, capture, ordered delivery and input.reset.
class AndroidPenInput {
  AndroidPenInput({
    required this.project,
    required this.clamp,
    required this.send,
    required this.takeOver,
  });

  final Offset? Function(Offset) project;
  final Offset Function(Offset) clamp;
  final void Function(Map<String, dynamic>) send;
  final VoidCallback takeOver;
  final _forwardedFingers = <int>{};
  final _ignoredFingers = <int>{};
  final _heldMice = <int, int>{}; // device -> contact pointer
  final _ignoredMice = <int, ({int pointer, int since})>{};
  int? _device, _pointer;
  PointerDeviceKind? _kind;
  int _time = -1, _retiredAt = -1, _buttons = 0;
  int _revision = 0;
  // On capture loss a held side button must not become a fresh click just
  // because Android reports another hover sample for the same pen.
  ({int device, PointerDeviceKind kind})? _blockedPen;
  int _blockedBarrel = 0;
  int? _retiredDevice;
  PointerDeviceKind? _retiredKind;
  Offset? _anchor;
  bool _contacting = false, _nativeReady = false;

  /// Windows takes a second press for a double click only when it lands within
  /// 4×4 pixels of the first, and a pen in the hand comes down a millimetre
  /// beside it. So the contact that follows a tap this soon (Windows' own time,
  /// in microseconds) and this near (dp) is pressed where the tap was, for as
  /// long as it is a tap itself: a contact that stays within Android's own slop.
  static const _doubleTap = 500000, _near = 10.0, _slop = 8.0;

  /// The contact on the glass, or the last one, while it is a tap of the tip
  /// alone; and where the tap before it was pressed, while this is its second.
  ({int device, PointerDeviceKind kind, int at, Offset local, Offset point})?
  _tap;
  Offset? _first;

  bool get active => _device != null;
  bool get contacting => _contacting;
  int get buttons => _buttons;

  static bool _pen(PointerDeviceKind kind) =>
      kind == PointerDeviceKind.stylus ||
      kind == PointerDeviceKind.invertedStylus;
  static bool _valid(Offset? point) =>
      point != null &&
      point.dx.isFinite &&
      point.dy.isFinite &&
      point.dx >= 0 &&
      point.dx <= 1 &&
      point.dy >= 0 &&
      point.dy <= 1;

  bool get _suppressFingers => active && (_contacting || _nativeReady);

  /// Call for every pointer kind, before the existing finger/mouse route.
  /// Pen events are always consumed, including outside the picture.
  bool handle(PointerEvent event) {
    if (_pen(event.kind)) {
      _handlePen(event);
      return true;
    }
    if (event.kind == PointerDeviceKind.mouse ||
        event.kind == PointerDeviceKind.trackpad) {
      final ignored = _ignoredMice[event.device];
      if (ignored != null && event is! PointerScrollEvent) {
        final released =
            event is PointerUpEvent ||
            event is PointerCancelEvent ||
            ((event is PointerDownEvent ||
                    event is PointerMoveEvent ||
                    event is PointerHoverEvent) &&
                event.buttons == 0);
        if (released && event.timeStamp.inMicroseconds >= ignored.since) {
          _ignoredMice.remove(event.device);
          _heldMice.remove(event.device);
        }
        // Consume even the ending event: an old device's up must not release
        // the existing view's global button state for a different new mouse.
        return true;
      }
      if (active && event.timeStamp.inMicroseconds < _time) return true;
      // A two-finger pan can coexist with pen proximity. Keep the native
      // owner for palm rejection until exit. A held tip or barrel owns a drag.
      if (event is PointerPanZoomStartEvent ||
          event is PointerPanZoomUpdateEvent ||
          event is PointerPanZoomEndEvent) {
        return _contacting || _buttons != 0;
      }
      final explicit =
          event is PointerDownEvent ||
          event is PointerScrollEvent ||
          (event is PointerMoveEvent && event.buttons != 0);
      if (explicit) _tap = null;
      if (active && explicit) {
        // Fence queued pen work first. These ups belong to the new pointer
        // epoch and must not be discarded along with the old queued work.
        takeOver();
        release();
      } else if (active) {
        _observeMouse(event);
        return true;
      }
      _observeMouse(event);
      return false;
    }
    if (event.kind != PointerDeviceKind.touch) return false;
    final ending = event is PointerUpEvent || event is PointerCancelEvent;
    if (_ignoredFingers.contains(event.pointer)) {
      if (ending) _ignoredFingers.remove(event.pointer);
      return true;
    }
    if (_suppressFingers) {
      _forwardedFingers.remove(event.pointer);
      if (!ending) _ignoredFingers.add(event.pointer);
      return true;
    }
    if (event is PointerDownEvent) {
      if (active) {
        takeOver();
        release();
      }
      _tap = null;
      _forwardedFingers.add(event.pointer);
      return false;
    }
    if (_forwardedFingers.contains(event.pointer)) {
      if (ending) _forwardedFingers.remove(event.pointer);
      return false;
    }
    // A held/retired contact does not become a new gesture after pen exit.
    return true;
  }

  /// Flutter can cancel a contact by pointer alone, with no tool or time.
  /// The caller still handles a live mouse press or a real finger gesture.
  bool cancelPointer(int pointer) {
    if (_contacting && _pointer == pointer) {
      _cancelOwner();
      return true;
    }
    _forgetMousePointer(pointer);
    return false;
  }

  void _forgetMousePointer(int pointer) {
    _heldMice.removeWhere((_, held) => held == pointer);
    _ignoredMice.removeWhere((_, retired) => retired.pointer == pointer);
  }

  /// A mouse held through a pen takeover stays suppressed across [reset].
  /// Observe its last Up or Cancel even when input cannot be sent. Never
  /// acquire a pointer, take over a gesture or send an event on this path.
  void observeBlockedEnd(PointerEvent event) {
    if (_ignoredMice.isEmpty) return;
    if (event is PointerCancelEvent &&
        event.device == 0 &&
        event.kind == PointerDeviceKind.touch) {
      _forgetMousePointer(event.pointer);
      return;
    }
    if (event is! PointerUpEvent && event is! PointerCancelEvent) return;
    // Flutter reports keyboard-cover button presses as mouse contacts too.
    if (event.kind != PointerDeviceKind.mouse) return;
    final retired = _ignoredMice[event.device];
    if (retired != null &&
        retired.pointer == event.pointer &&
        event.timeStamp.inMicroseconds >= retired.since) {
      _ignoredMice.remove(event.device);
    }
  }

  /// The last hardware mouse left. Android may never send its final Up.
  /// Do not drop the pen owner or the palm-rejection state along with it.
  void mouseDisconnected() {
    _heldMice.clear();
    _ignoredMice.clear();
  }

  void _observeMouse(PointerEvent event) {
    if (event is PointerCancelEvent || event is PointerRemovedEvent) {
      _heldMice.remove(event.device);
    } else if (event is PointerDownEvent ||
        event is PointerMoveEvent ||
        event is PointerUpEvent ||
        event is PointerHoverEvent) {
      if (event.buttons == 0) {
        _heldMice.remove(event.device);
      } else {
        _heldMice[event.device] = event.pointer;
      }
    }
  }

  /// A button can be lifted while the app has no input capture. Observe
  /// only that release, without taking ownership or moving the remote cursor.
  void observeBlockedHover(PointerHoverEvent event) {
    final at = event.timeStamp.inMicroseconds;
    if (_blockedPen == null ||
        _blockedPen != (device: event.device, kind: event.kind) ||
        active ||
        at <= _time) {
      return;
    }
    _time = at;
    if (event.buttons & kPrimaryStylusButton == 0) {
      _blockedBarrel &= ~kSecondaryMouseButton;
    }
    if (event.buttons & kSecondaryStylusButton == 0) {
      _blockedBarrel &= ~kMiddleMouseButton;
    }
    if (_blockedBarrel == 0) _blockedPen = null;
  }

  void _handlePen(PointerEvent event) {
    final at = event.timeStamp.inMicroseconds;
    if (at < 0 || at < _time) return;
    final down = event is PointerDownEvent;
    final hover = event is PointerHoverEvent;
    final end =
        event is PointerUpEvent ||
        event is PointerCancelEvent ||
        event is PointerRemovedEvent ||
        event is PointerExitEvent;
    if (active) {
      if (event.device != _device || event.kind != _kind) return;
      if (_contacting &&
          event.pointer != _pointer &&
          event is! PointerRemovedEvent &&
          event is! PointerExitEvent) {
        return;
      }
      if (down && _contacting) return;
    } else {
      if (!down && !hover) return;
      if (event.device == _retiredDevice &&
          event.kind == _retiredKind &&
          at <= _retiredAt &&
          !down) {
        return;
      }
      // Proximity alone never steals an existing hardware mouse drag or an
      // already forwarded finger gesture. Explicit pen contact may take over.
      if (!down && (_heldMice.isNotEmpty || _forwardedFingers.isNotEmpty)) {
        return;
      }
      final point = project(event.localPosition);
      if (!_valid(point)) return;
      final before = _revision;
      takeOver();
      if (_revision != before) return;
      _ignoredFingers.addAll(_forwardedFingers);
      _forwardedFingers.clear();
      for (final held in _heldMice.entries) {
        _ignoredMice[held.key] = (pointer: held.value, since: at);
      }
      _heldMice.clear();
      _device = event.device;
      _kind = event.kind;
      _anchor = point;
      _revision++;
    }
    _time = at;
    if (event is PointerCancelEvent ||
        event is PointerRemovedEvent ||
        event is PointerExitEvent) {
      // Terminal metadata can omit position; never move to an invented zero.
      _cancelOwner();
      return;
    }
    if (down) {
      final point = project(event.localPosition);
      if (!_valid(point)) {
        release();
        return;
      }
      _first = _second(event) ? _tap!.point : null;
      _tap = _barrel(event)
          ? null
          : (
              device: event.device,
              kind: event.kind,
              at: at,
              local: event.localPosition,
              point: point!,
            );
      _anchor = _first ?? point;
      _pointer = event.pointer;
      _contacting = true;
    } else if (event is PointerUpEvent) {
      _still(event);
      if (_first == null) {
        _point(event.localPosition, anchored: true);
      } else {
        // The two belong together. A third tap is one of its own again.
        _first = _tap = null;
      }
      _contacting = false;
      if (!_nativeReady) {
        release();
        return;
      }
    } else if (event is PointerMoveEvent || hover) {
      if (_contacting) _still(event);
      if (_first == null &&
          !_point(event.localPosition, anchored: _contacting)) {
        if (!_contacting) release();
        return;
      }
    } else if (!end) {
      return;
    }
    var desired = 0;
    final primary = (event.buttons & kPrimaryStylusButton) != 0;
    final secondary = (event.buttons & kSecondaryStylusButton) != 0;
    if (_contacting && !primary) desired |= kPrimaryMouseButton;
    if (primary) desired |= kSecondaryMouseButton;
    if (secondary) desired |= kMiddleMouseButton;
    if (!_nativeReady && !_contacting) desired = 0;
    if (_blockedPen == (device: event.device, kind: event.kind)) {
      // A new tip contact is explicit. Hover must first show a release for
      // each held button, without suppressing an independent button.
      _blockedBarrel &= down ? 0 : desired;
      desired &= ~_blockedBarrel;
      if (_blockedBarrel == 0) _blockedPen = null;
    }
    _update(desired);
    // Missing native exit support uses contact-only ownership/suppression.
    if (!_nativeReady && !_contacting) _retire();
  }

  static bool _barrel(PointerEvent event) =>
      event.buttons & (kPrimaryStylusButton | kSecondaryStylusButton) != 0;

  /// Whether this contact is the second of a double tap: the same pen again, on
  /// a picture that has not moved in between.
  bool _second(PointerEvent down) {
    final tap = _tap;
    return tap != null &&
        !_barrel(down) &&
        down.device == tap.device &&
        down.kind == tap.kind &&
        down.timeStamp.inMicroseconds - tap.at <= _doubleTap &&
        (down.localPosition - tap.local).distance <= _near &&
        project(tap.local) == tap.point;
  }

  /// A contact that goes further or uses the barrel is no tap any more: from
  /// here on it is where the pen is, also when the pen comes back.
  void _still(PointerEvent event) {
    final tap = _tap;
    if (tap != null &&
        !_barrel(event) &&
        (event.localPosition - tap.local).distance <= _slop) {
      return;
    }
    _first = _tap = null;
  }

  bool _point(Offset position, {required bool anchored}) {
    final point = project(position);
    if (_valid(point)) {
      _anchor = point;
      return true;
    }
    if (!anchored) return false;
    final edge = clamp(position);
    if (_valid(edge)) _anchor = edge;
    return _anchor != null;
  }

  void _update(int desired) {
    final point = _anchor;
    if (point == null) return;
    final owner = _revision;
    // The integrator flushes its pending move before each button transition.
    send({'type': 'input', 'event': 'move', 'x': point.dx, 'y': point.dy});
    if (_revision != owner || !active) return;
    for (final down in [false, true]) {
      for (final entry in const [
        (kPrimaryMouseButton, 'left'),
        (kSecondaryMouseButton, 'right'),
        (kMiddleMouseButton, 'middle'),
      ]) {
        final was = (_buttons & entry.$1) != 0;
        final next = (desired & entry.$1) != 0;
        if (was != next && next == down) {
          send({
            'type': 'input',
            'event': 'button',
            'button': entry.$2,
            'down': down,
            'x': point.dx,
            'y': point.dy,
          });
          if (_revision != owner || !active) return;
        }
      }
    }
    _buttons = desired;
  }

  void _retire() {
    _revision++;
    if (active) {
      _retiredDevice = _device;
      _retiredKind = _kind;
      _retiredAt = _time;
    }
    _device = _pointer = null;
    _kind = null;
    // Between two taps the pen may leave and come back; a contact that is
    // taken away was no tap.
    if (_contacting) _tap = null;
    _first = null;
    _contacting = false;
    _buttons = 0;
    _anchor = null;
  }

  /// Emit only this pen owner's ups; keep palm tombstones until Up/Cancel.
  void release() {
    if (_buttons != 0) _update(0);
    _retire();
  }

  void _cancelOwner() {
    if (active) takeOver();
    release();
  }

  /// Clear-only: the outer release owns the actual Host input.reset.
  /// Capability stays valid while the same native subscription is alive.
  /// A retired held mouse still needs its own observed release before reuse.
  void reset() {
    final barrel = _buttons & (kSecondaryMouseButton | kMiddleMouseButton);
    if (active && barrel != 0) {
      final pen = (device: _device!, kind: _kind!);
      if (_blockedPen != pen) _blockedBarrel = 0;
      _blockedPen = pen;
      _blockedBarrel |= barrel;
    }
    _retire();
    _tap = null;
    _forwardedFingers.clear();
    _ignoredFingers.clear();
    _heldMice.clear();
  }

  void signal(dynamic raw) {
    if (raw is! Map) return;
    if (raw.length == 2 &&
        raw['type'] == 'ready' &&
        raw['protocol'] == 'pen-signals-v1') {
      _nativeReady = true;
      return;
    }
    if (raw.length == 1 && raw['type'] == 'unavailable') {
      _nativeReady = false;
      _cancelOwner();
      return;
    }
    if (raw.length != 4 ||
        raw['type'] != 'exit' ||
        raw['device'] is! int ||
        raw['timeMicros'] is! int ||
        (raw['kind'] != 'stylus' && raw['kind'] != 'invertedStylus')) {
      return;
    }
    final time = raw['timeMicros'] as int;
    if (!_nativeReady ||
        !active ||
        raw['device'] != _device ||
        raw['kind'] != _kind!.name ||
        time < 0 ||
        time < _time) {
      return;
    }
    _time = time;
    _cancelOwner();
  }
}

/// Optional EventChannel metadata. No input, device identity or exit is replayed;
/// a second view receives only the current subscription's ready capability.
class AndroidPenSignals {
  static const _name = 'multitap/pen-input';
  static const _codec = StandardMethodCodec();
  static const _method = MethodChannel(_name, _codec);
  static const _unavailable = <String, Object>{'type': 'unavailable'};
  static const _ready = <String, Object>{
    'type': 'ready',
    'protocol': 'pen-signals-v1',
  };
  static bool _wanted = false, _needsCancel = false, _isReady = false;
  static int _generation = 0;
  static Future<void> _serial = Future<void>.value();
  static final _hub = StreamController<Object?>.broadcast(
    onListen: _listen,
    onCancel: _cancel,
  );
  static final Stream<Object?> events = Stream<Object?>.multi((sink) {
    final subscription = _hub.stream.listen(sink.add);
    if (_wanted && _isReady) sink.add(_ready);
    sink.onCancel = subscription.cancel;
  }, isBroadcast: true);

  static void _failed() {
    _isReady = false;
    if (_wanted) _hub.add(_unavailable);
  }

  static void _listen() {
    _wanted = true;
    _isReady = false;
    final owner = ++_generation;
    // Use the ordinary EventChannel listen/cancel wire, catching an absent
    // optional plugin locally instead of reporting it as a Flutter error.
    ServicesBinding.instance.defaultBinaryMessenger.setMessageHandler(_name, (
      message,
    ) async {
      if (!_wanted || owner != _generation) return null;
      if (message == null) {
        _failed();
        return null;
      }
      try {
        final raw = _codec.decodeEnvelope(message);
        if (raw is Map &&
            raw.length == 2 &&
            raw['type'] == 'ready' &&
            raw['protocol'] == 'pen-signals-v1') {
          _isReady = true;
        }
        _hub.add(raw);
      } catch (_) {
        _failed();
      }
      return null;
    });
    _serial = _serial.then((_) async {
      if (!_wanted || owner != _generation) return;
      _needsCancel = true;
      try {
        await _method
            .invokeMethod<void>('listen')
            .timeout(const Duration(seconds: 2));
      } catch (_) {
        if (_wanted && owner == _generation) _failed();
      }
    });
  }

  static void _cancel() {
    _wanted = _isReady = false;
    ++_generation;
    ServicesBinding.instance.defaultBinaryMessenger.setMessageHandler(
      _name,
      null,
    );
    _serial = _serial.then((_) async {
      if (!_needsCancel) return;
      _needsCancel = false;
      try {
        await _method
            .invokeMethod<void>('cancel')
            .timeout(const Duration(seconds: 2));
      } catch (_) {
        // Optional plugin missing, teardown failure or timeout: no retry.
      }
    });
  }
}
