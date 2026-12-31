import 'dart:ui' show Rect;

import 'package:flutter/gestures.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_mouse.dart';
import 'package:multitap_client/android/android_touch.dart';

void main() {
  const view = AndroidPictureView(
    area: Rect.fromLTWH(0, 0, 300, 200),
    fitted: Rect.fromLTWH(50, 50, 200, 100),
  );
  const center = Offset(150, 100);
  late AndroidMouseInput mouse;
  setUp(() => mouse = AndroidMouseInput());

  AndroidMouseSample? send(PointerEvent e, {bool captured = true}) =>
      mouse.update(e, view, captured: captured);
  PointerDownEvent press(int buttons) => PointerDownEvent(
    kind: PointerDeviceKind.mouse,
    device: 4,
    pointer: 12,
    position: center,
    buttons: buttons,
  );
  const lift = PointerUpEvent(
    kind: PointerDeviceKind.mouse,
    device: 4,
    pointer: 12,
    position: center,
  );

  test('All button transitions leave exactly the requested mask, with no repeated edges', () {
    const names = {
      'left': kPrimaryMouseButton,
      'right': kSecondaryMouseButton,
      'middle': kMiddleMouseButton,
    };
    for (var previous = 1; previous <= 7; previous++) {
      for (var next = 0; next <= 7; next++) {
        var mask = 0;
        void apply(List<Map<String, dynamic>> changes) {
          for (final change in changes) {
            final bit = names[change['button']]!;
            expect(change['down'], (mask & bit) == 0);
            expect((change['x'], change['y']), (.5, .5));
            mask ^= bit;
          }
        }

        apply(send(press(previous))!.changes);
        expect(mask, previous);
        final step = send(
          PointerMoveEvent(
            kind: PointerDeviceKind.mouse,
            device: 4,
            pointer: 12,
            position: center,
            buttons: next,
          ),
        )!;
        final changed = previous ^ next;
        expect(
          step.changes,
          hasLength(names.values.where((b) => b & changed != 0).length),
        );
        apply(step.changes);
        expect(mask, next);
        apply(mouse.release());
        expect(mask, 0);
        expect(mouse.release(), isEmpty);
        expect(send(lift), isNull);
      }
    }
  });

  test('A new press can request capture, an old motion or release cannot', () {
    expect(
      send(const PointerHoverEvent(position: center), captured: false),
      isNull,
    );
    expect(
      send(press(kPrimaryMouseButton), captured: false)!.changes.single['down'],
      true,
    );
    mouse.reset();
    expect(
      send(
        const PointerMoveEvent(
          kind: PointerDeviceKind.mouse,
          device: 4,
          pointer: 12,
          position: center,
          buttons: kPrimaryMouseButton,
        ),
      ),
      isNull,
    );
    expect(send(lift), isNull);
    expect(mouse.pressed, isFalse);
    expect(send(press(kPrimaryMouseButton))!.at, const Offset(.5, .5));
    expect(send(lift)!.changes.single['down'], false);
  });

  test(
    'The same pointer number on a different device cannot end or move a drag',
    () {
      send(press(kMiddleMouseButton));
      expect(
        send(
          const PointerCancelEvent(
            kind: PointerDeviceKind.mouse,
            device: 5,
            pointer: 12,
          ),
        ),
        isNull,
      );
      expect(
        send(
          const PointerMoveEvent(
            kind: PointerDeviceKind.mouse,
            device: 4,
            pointer: 13,
            position: Offset(60, 60),
          ),
        ),
        isNull,
      );
      expect(mouse.pressed, isTrue);
      final released = send(lift)!.changes.single;
      expect(released['button'], 'middle');
      expect(released['down'], false);
    },
  );

  test('Beside the picture a mouse is at its nearest edge, pressed or not', () {
    PointerHoverEvent hover(Offset at) =>
        PointerHoverEvent(kind: PointerDeviceKind.mouse, position: at);
    // Above, below, and past a corner of the picture (50, 50, 250, 150).
    expect(send(hover(const Offset(150, 3)))!.at, const Offset(.5, 0));
    expect(send(hover(const Offset(100, 199)))!.at, const Offset(.25, 1));
    expect(send(hover(const Offset(299, 0)))!.at, const Offset(1, 0));
    expect(send(hover(const Offset(double.nan, 0))), isNull);
    // Android's pointer still stands for itself while the desktop does not
    // have the input.
    expect(send(hover(const Offset(150, 3)), captured: false), isNull);
    final pressed = send(
      const PointerDownEvent(
        kind: PointerDeviceKind.mouse,
        device: 4,
        pointer: 12,
        position: Offset(10, 100),
        buttons: kPrimaryMouseButton,
      ),
    )!;
    expect(pressed.at, const Offset(0, .5));
    expect(pressed.changes.single, containsPair('x', 0.0));
    expect(pressed.changes.single, containsPair('y', .5));
    expect(send(lift)!.changes.single['down'], false);
    // A press nowhere begins nothing.
    expect(
      send(
        const PointerDownEvent(
          kind: PointerDeviceKind.mouse,
          position: Offset(double.nan, double.nan),
          buttons: kPrimaryMouseButton,
        ),
      ),
      isNull,
    );
    expect(mouse.pressed, isFalse);
  });

  test('A drag can return from a corner and an invalid release uses its last point', () {
    send(press(kPrimaryMouseButton));
    Offset? move(Offset to) => send(
      PointerMoveEvent(
        kind: PointerDeviceKind.mouse,
        device: 4,
        pointer: 12,
        position: to,
        buttons: kPrimaryMouseButton,
      ),
    )?.at;
    expect(move(const Offset(-80, 500)), const Offset(0, 1));
    expect(move(const Offset(200, 75)), const Offset(.75, .25));
    const invalid = PointerUpEvent(
      kind: PointerDeviceKind.mouse,
      device: 4,
      pointer: 12,
      position: Offset(double.nan, double.infinity),
    );
    final release = send(invalid)!;
    expect(release.at, const Offset(.75, .25));
    expect(release.changes.single['down'], false);
    expect(mouse.pressed, isFalse);
  });
}
