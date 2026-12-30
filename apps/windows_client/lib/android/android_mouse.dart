import 'package:flutter/gestures.dart';

import 'android_touch.dart';

/// A position and its button changes must reach the cursor and the desktop
/// together. An empty list means a plain move, eligible for coalescing.
typedef AndroidMouseSample = ({Offset at, List<Map<String, dynamic>> changes});

// The side buttons (8, 16) are not here: Android reports them as Back and
// Forward keys (AndroidMouseButtons.kt), and to Flutter only while another
// button is held, which would send them twice.
const _buttonNames = [
  (kPrimaryMouseButton, 'left'),
  (kSecondaryMouseButton, 'right'),
  (kMiddleMouseButton, 'middle'),
];

List<Map<String, dynamic>> _changes(int before, int after, Offset at) {
  if (before == after) return const [];
  // When the mask swaps buttons, release the old one before pressing the new
  // one. A real chord (left, both, right) still keeps the overlap.
  return [
    for (final down in [false, true])
      for (final (mask, name) in _buttonNames)
        if ((before ^ after) & mask != 0 && (after & mask != 0) == down)
          <String, dynamic>{
            'type': 'input',
            'event': 'button',
            'button': name,
            'down': down,
            'x': at.dx,
            'y': at.dy,
          },
  ];
}

/// Absolute mouse and keyboard-cover clicks share one desktop pointer. A
/// drag belongs to the device AND the contact which started it.
class AndroidMouseInput {
  ({int device, int pointer, int buttons, Offset at})? _press;

  bool get pressed => _press != null;

  bool ownsPointer(int pointer) => _press?.pointer == pointer;

  bool otherDevice(PointerEvent event) =>
      pressed && _press!.device != event.device;

  /// Filter before pen arbitration so an ignored, still-held mouse cannot
  /// reclaim a drag on a later move. Scroll signals have no contact ID.
  bool accepts(PointerEvent event) {
    final press = _press;
    if (press == null) return event is! PointerMoveEvent;
    return press.device == event.device &&
        (event is PointerScrollEvent || press.pointer == event.pointer);
  }

  /// The session released all input. No synthetic ups are due.
  void reset() => _press = null;

  /// Android gave its pointer to the app while buttons were down
  /// (pointer-hold-v1, android_held_mouse.dart): they stay down on the
  /// desktop and the capture answers for them from here. Which ones, as the
  /// native mask (left 1, right 2, middle 4).
  int take() {
    final press = _press;
    reset();
    return press == null
        ? 0
        : press.buttons &
              (kPrimaryMouseButton |
                  kSecondaryMouseButton |
                  kMiddleMouseButton);
  }

  /// Explicit pen takeover needs the old button releases at the last point.
  List<Map<String, dynamic>> release() {
    final press = _press;
    reset();
    return press == null ? const [] : _changes(press.buttons, 0, press.at);
  }

  AndroidMouseSample? update(
    PointerEvent event,
    AndroidPictureView view, {
    required bool captured,
  }) {
    final old = _press;
    if (!accepts(event)) return null;
    if (event is PointerCancelEvent) {
      // Cancel can carry a synthetic (0, 0) or no usable coordinates.
      return old == null ? null : (at: old.at, changes: release());
    }
    if (event is PointerUpEvent && old == null) return null;
    if (event is! PointerDownEvent &&
        event is! PointerMoveEvent &&
        event is! PointerUpEvent &&
        event is! PointerHoverEvent) {
      return null;
    }
    if (event is PointerHoverEvent && (old != null || !captured)) return null;
    final local = event.localPosition;
    final point = local.isFinite ? view.normalize(local) : null;
    if (point == null && (old == null || event is PointerDownEvent)) {
      return null;
    }
    // A held drag continues along the nearest edge in the letterbox. An
    // unpressed mouse outside the picture never starts a desktop action.
    final at =
        point ?? (local.isFinite ? view.normalizeClamped(local) : old!.at);
    if (event is PointerHoverEvent) return (at: at, changes: const []);
    // Flutter can report additional mouse buttons on Move, with Down and Up
    // only for the first press and the last release.
    final next = event is PointerUpEvent ? 0 : event.buttons;
    final changes = _changes(old?.buttons ?? 0, next, at);
    if (!captured && changes.isEmpty) return null;
    _press = next == 0
        ? null
        : (device: event.device, pointer: event.pointer, buttons: next, at: at);
    return (at: at, changes: changes);
  }
}
