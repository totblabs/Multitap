import 'dart:io';

import 'package:flutter/gestures.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/windows_wheel.dart';
import 'package:multitap_client/ui/trackpad_scroll.dart';

void main() {
  const start = PointerPanZoomStartEvent(pointer: 8, device: 4);
  const end = PointerPanZoomEndEvent(pointer: 8, device: 4);
  const pan = PointerPanZoomUpdateEvent(
    pointer: 8,
    device: 4,
    pan: Offset(0, 12),
  );
  const wheel = PointerScrollEvent(device: 4, scrollDelta: Offset(0, -30));

  // What Flutter's Windows engine makes of a wheel message of `units`:
  // units / 120 notches of [multiplier] pixels, over the view's pixel ratio.
  PointerScrollEvent message(
    int units, {
    int multiplier = 100,
    double ratio = 1,
    bool horizontal = false,
  }) {
    final pixels = units / 120 * multiplier / ratio;
    return PointerScrollEvent(
      scrollDelta: horizontal ? Offset(pixels, 0) : Offset(0, -pixels),
    );
  }

  test('A wheel message keeps its own size, not a notch each', () {
    final pad = TrackpadScroll(wheelMultiplier: 100);
    expect(
      [
        for (var i = 0; i < 4; i++)
          pad.wheel(message(-30), devicePixelRatio: 1)?.delta,
      ],
      [-30, -30, -30, -30],
    );
    expect(
      pad.wheel(message(120), devicePixelRatio: 1),
      (delta: 120, horizontal: false),
    );
    expect(
      pad.wheel(message(240, ratio: 1.5), devicePixelRatio: 1.5)?.delta,
      240,
    );
    expect(
      pad.wheel(
        message(15, ratio: 1.25, horizontal: true),
        devicePixelRatio: 1.25,
      ),
      (delta: 15, horizontal: true),
    );
    // One line a notch: the engine's 33 pixels, not 33.3.
    final oneLine = TrackpadScroll(wheelMultiplier: 33);
    expect(
      oneLine
          .wheel(message(8, multiplier: 33, ratio: 1.75), devicePixelRatio: 1.75)
          ?.delta,
      8,
    );
    expect(
      oneLine
          .wheel(message(-120, multiplier: 33, ratio: 2), devicePixelRatio: 2)
          ?.delta,
      -120,
    );
    // More than a hundred notches at once is cut there.
    expect(
      pad
          .wheel(
            const PointerScrollEvent(scrollDelta: Offset(0, -1e300)),
            devicePixelRatio: 3,
          )
          ?.delta,
      12000,
    );
    // No pixel ratio, or no multiplier: one notch a message, as before.
    expect(pad.wheel(message(-30))?.delta, -120);
    expect(
      pad.wheel(message(-30), devicePixelRatio: double.nan)?.delta,
      -120,
    );
    expect(
      TrackpadScroll().wheel(message(-30), devicePixelRatio: 1)?.delta,
      -120,
    );
    expect(
      TrackpadScroll(
        wheelMultiplier: 0,
      ).wheel(message(-30), devicePixelRatio: 1)?.delta,
      -120,
    );
  });

  test("The Windows engine's pixels per wheel notch", () {
    expect(
      [
        for (final lines in [1, 2, 3, 4, 5, 10, 100])
          WindowsWheel.engineMultiplier(lines),
      ],
      [33, 66, 100, 133, 166, 333, 3333],
    );
    // Worked out in a float, as the engine does (a double gives 16777233).
    expect(WindowsWheel.engineMultiplier(503317), 16777234);
    expect(WindowsWheel.engineMultiplier(0), isNull);
    // WHEEL_PAGESCROLL: one page a notch, beyond an int in the engine.
    expect(WindowsWheel.engineMultiplier(0xFFFFFFFF), isNull);
  });

  test('The wheel setting is read from Windows', () {
    final query = Process.runSync('reg', [
      'query',
      r'HKCU\Control Panel\Desktop',
      '/v',
      'WheelScrollLines',
    ]);
    final saved = RegExp(
      r'WheelScrollLines\s+REG_SZ\s+(\d+)',
    ).firstMatch('${query.stdout}');
    expect(saved, isNotNull, reason: '${query.stdout}${query.stderr}');
    final lines = int.parse(saved!.group(1)!);
    expect(WindowsWheel.readLines(), lines);
    addTearDown(() => WindowsWheel.multiplier = null);
    WindowsWheel.load();
    expect(WindowsWheel.multiplier, WindowsWheel.engineMultiplier(lines));
  }, skip: !Platform.isWindows);

  test('Trackpad handoff ignores a late end from another device with the same pointer', () {
    final pad = TrackpadScroll()..start(start);
    pad.end(const PointerPanZoomEndEvent(pointer: 8, device: 5));
    expect(pad.update(pan), (delta: 30, horizontal: false));
    expect(pad.wheel(wheel), isNull);
    pad.end(end);
    expect(pad.wheel(wheel)?.delta, 120);
  });

  test('Trackpad handoff only releases the cancelled pointer', () {
    final pad = TrackpadScroll()..start(start);
    expect(pad.cancel(const PointerCancelEvent(pointer: 9)), isFalse);
    expect(
      pad.cancel(const PointerCancelEvent(pointer: 8, device: 5)),
      isFalse,
    );
    expect(
      pad.cancel(
        const PointerCancelEvent(pointer: 8, kind: PointerDeviceKind.mouse),
      ),
      isFalse,
    );
    expect(pad.update(pan)?.delta, 30);
    expect(pad.cancel(const PointerCancelEvent(pointer: 8)), isTrue);
    expect(pad.update(pan), isNull);
    expect(pad.wheel(wheel)?.delta, 120);
  });

  for (final signal in [
    const PointerPanZoomUpdateEvent(pointer: 8, device: 4, scale: 1.3),
    const PointerPanZoomUpdateEvent(pointer: 8, device: 4, rotation: 0.2),
    const PointerPanZoomUpdateEvent(
      pointer: 8,
      device: 4,
      pan: Offset(double.nan, 0),
    ),
  ]) {
    test('Trackpad handoff keeps a rejected gesture quiet until release '
        '(${signal.scale}, ${signal.rotation}, ${signal.pan.dx})', () {
      final pad = TrackpadScroll()..start(start);
      expect(pad.update(signal), isNull);
      expect(pad.update(pan), isNull);
      expect(pad.wheel(wheel), isNull);
      expect(
        pad
            .wheel(
              const PointerScrollEvent(device: 5, scrollDelta: Offset(0, 1)),
            )
            ?.delta,
        -120,
      );
      pad.end(end);
      expect(pad.wheel(wheel)?.delta, 120);
      pad.start(start);
      expect(pad.update(pan)?.delta, 30);
      pad.reset();
      expect(pad.update(pan), isNull);
      expect(pad.wheel(wheel)?.delta, 120);
    });
  }
}
