import 'package:flutter/gestures.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_screen.dart';
import 'package:multitap_client/android/android_trackpad.dart';

void main() {
  late AndroidTrackpad pad;
  setUp(() => pad = AndroidTrackpad());

  int? wheel(Offset pixels, {int device = 9, int ms = 0}) => pad
      .scroll(
        PointerScrollEvent(
          device: device,
          timeStamp: Duration(milliseconds: ms),
          scrollDelta: pixels,
        ),
      )
      ?.delta;

  test('A notch of a wheel is 120 units, as on Windows, however fast', () {
    // Android scrolls 64 dp for one; half a notch of a fine wheel is half.
    for (var n = 0; n < 5; n++) {
      expect(wheel(const Offset(0, 64), ms: n * 20), -120);
      expect(wheel(const Offset(0, -64), ms: n * 20 + 10), 120);
    }
    expect(wheel(const Offset(-64, 0), ms: 200), 120);
    expect(wheel(const Offset(0, -32), ms: 300), 60);
    expect(wheel(const Offset(0, -192), ms: 320), 360);
  });

  test('A notch is counted in the whole pixels of this display', () {
    for (final density in [1.0, 1.9125, 2.0, 2.3375, 2.625, 3.0]) {
      final metrics = AndroidScreenDensity.parse({
        'xdpi': 274.3,
        'ydpi': 274.3,
        'width': 2560.0,
        'height': 1600.0,
        'wheelX': (64 * density).round() / density,
        'wheelY': (64 * density).round() / density,
      })!;
      for (var n = 0; n < 5; n++) {
        final step = pad.scroll(
          PointerScrollEvent(
            timeStamp: Duration(milliseconds: n * 20),
            scrollDelta: Offset(0, (64 * density).round() / density),
          ),
          notch: metrics.wheel,
        );
        expect(step, (delta: -120, horizontal: false), reason: '$density');
      }
    }
    // All of the display's measures come together or not at all.
    expect(
      AndroidScreenDensity.parse({
        'xdpi': 274.3,
        'ydpi': 274.3,
        'width': 2560.0,
        'height': 1600.0,
        'wheelX': 64.0,
      }),
      isNull,
    );
  });

  test('A stray end cannot clear another device or pointer', () {
    const start = PointerPanZoomStartEvent(pointer: 8, device: 4);
    pad.start(start);
    pad.end(const PointerPanZoomEndEvent(pointer: 8, device: 5));
    pad.end(const PointerPanZoomEndEvent(pointer: 9, device: 4));
    expect(pad.panning, isTrue);
    expect(pad.owns(start), isTrue);
    expect(
      pad.update(
        const PointerPanZoomUpdateEvent(
          pointer: 8,
          device: 4,
          pan: Offset(0, 12),
        ),
      ),
      (delta: 30, horizontal: false),
    );
    pad.end(const PointerPanZoomEndEvent(pointer: 8, device: 4));
    expect(pad.panning, isFalse);
    pad.start(start);
    pad.reset();
    expect(pad.owns(start), isFalse);
    expect(pad.panning, isFalse);
  });

  test('Trackpad and mouse signals are separated by device during a pan', () {
    pad.start(const PointerPanZoomStartEvent(pointer: 2, device: 9));
    expect(wheel(const Offset(0, -64)), isNull);
    expect(wheel(const Offset(0, -64), device: 10), 120);
    expect(
      pad.update(
        const PointerPanZoomUpdateEvent(
          pointer: 2,
          device: 9,
          pan: Offset(-48, 0),
        ),
      ),
      (delta: 120, horizontal: true),
    );
    pad.end(const PointerPanZoomEndEvent(pointer: 2, device: 9));
    expect(wheel(const Offset(-64, 0)), 120);
    expect(wheel(const Offset(64, 0)), -120);
  });

  test(
    'Small deltas do not bleed into a different device, axis, swipe or session',
    () {
      const down = Offset(0, .16);
      expect(wheel(down), isNull);
      expect(wheel(down, device: 10), isNull);
      expect(wheel(down), isNull);
      expect(wheel(const Offset(.16, 0)), isNull);
      expect(wheel(down), isNull);
      expect(wheel(down, ms: 300), isNull);
      pad.reset();
      expect(wheel(down, ms: 305), isNull);
      expect(wheel(down, ms: 310), -1);
    },
  );

  test('Invalid signals and late events leave no scroll after release', () {
    expect(wheel(const Offset(double.nan, 0)), isNull);
    expect(wheel(Offset.zero), isNull);
    expect(wheel(const Offset(0, -10000)), 1200);
    expect(wheel(const Offset(0, 64)), -120);
    pad.start(const PointerPanZoomStartEvent(pointer: 6, device: 9));
    pad.reset();
    expect(
      pad.update(
        const PointerPanZoomUpdateEvent(
          pointer: 6,
          device: 9,
          pan: Offset(0, 60),
        ),
      ),
      isNull,
    );
  });
}
