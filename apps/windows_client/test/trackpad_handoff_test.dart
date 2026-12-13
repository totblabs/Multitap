import 'package:flutter/gestures.dart';
import 'package:flutter_test/flutter_test.dart';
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
