import 'package:flutter/gestures.dart';
import 'package:flutter_test/flutter_test.dart';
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
    expect(wheel(const Offset(0, -40)), isNull);
    expect(wheel(const Offset(0, -40), device: 10), 120);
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
    expect(wheel(const Offset(-40, 0)), 120);
    expect(wheel(const Offset(40, 0)), -120);
  });

  test(
    'Small deltas do not bleed into a different device, axis, swipe or session',
    () {
      const down = Offset(0, .1);
      expect(wheel(down), isNull);
      expect(wheel(down, device: 10), isNull);
      expect(wheel(down), isNull);
      expect(wheel(const Offset(.1, 0)), isNull);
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
    expect(wheel(const Offset(0, 40)), -120);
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
