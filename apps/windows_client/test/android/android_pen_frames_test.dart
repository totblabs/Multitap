// The pen sent as a pen (pen-input-v1): what AndroidPenInput makes of the
// device's samples where the session takes a pen. Pure Dart, no view, no
// device. The pen as a mouse is android_pen_test.dart.
import 'dart:async';
import 'dart:math' as math;

import 'package:fake_async/fake_async.dart';
import 'package:flutter/gestures.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_pen.dart';
import 'package:multitap_client/data/pen_input.dart';

// The device's word, of an Android that says which way a pen leans.
const _ready = {'type': 'ready', 'protocol': 'pen-signals-v1', 'api': 34};

PointerEvent _event(
  String phase, {
  PointerDeviceKind kind = PointerDeviceKind.stylus,
  int device = 7,
  int pointer = 10,
  int time = 10,
  Offset point = const Offset(20, 30),
  int buttons = 0,
  double pressure = 0.5,
  double tilt = 0,
  double orientation = 0,
}) {
  final stamp = Duration(microseconds: time);
  return switch (phase) {
    'down' => PointerDownEvent(
      kind: kind,
      device: device,
      pointer: pointer,
      timeStamp: stamp,
      position: point,
      buttons: buttons,
      pressure: pressure,
      pressureMin: 0,
      pressureMax: 1,
      tilt: tilt,
      orientation: orientation,
    ),
    'move' => PointerMoveEvent(
      kind: kind,
      device: device,
      pointer: pointer,
      timeStamp: stamp,
      position: point,
      buttons: buttons,
      pressure: pressure,
      pressureMin: 0,
      pressureMax: 1,
      tilt: tilt,
      orientation: orientation,
    ),
    'up' => PointerUpEvent(
      kind: kind,
      device: device,
      pointer: pointer,
      timeStamp: stamp,
      position: point,
      buttons: buttons,
      pressureMin: 0,
      pressureMax: 1,
      tilt: tilt,
      orientation: orientation,
    ),
    'cancel' => PointerCancelEvent(
      kind: kind,
      device: device,
      pointer: pointer,
      timeStamp: stamp,
      position: point,
      buttons: buttons,
    ),
    'hover' => PointerHoverEvent(
      kind: kind,
      device: device,
      // Flutter's hover is not the contact's pointer.
      pointer: 0,
      timeStamp: stamp,
      position: point,
      buttons: buttons,
      pressureMin: 0,
      pressureMax: 1,
      tilt: tilt,
      orientation: orientation,
    ),
    'removed' => PointerRemovedEvent(
      kind: kind,
      device: device,
      pointer: pointer,
      timeStamp: stamp,
      position: point,
    ),
    _ => throw ArgumentError(phase),
  };
}

class _Rig {
  _Rig({bool ready = true}) {
    input = AndroidPenInput(
      // The picture is 100 by 100 on the glass, its corner at [picture].
      project: (glass) {
        final point = glass - picture;
        return point.dx < 0 || point.dy < 0 || point.dx > 100 || point.dy > 100
            ? null
            : point / 100;
      },
      clamp: (glass) => Offset(
        ((glass.dx - picture.dx) / 100).clamp(0.0, 1.0),
        ((glass.dy - picture.dy) / 100).clamp(0.0, 1.0),
      ),
      send: (event) {
        events.add(Map<String, dynamic>.from(event));
        onSend?.call(event);
      },
      takeOver: () => takeovers++,
      real: () {
        asked++;
        return granted;
      },
    );
    if (ready) input.signal(_ready);
  }
  late final AndroidPenInput input;

  /// The clock of [_test].
  late final FakeAsync clock;

  /// Until a pen that left is said to be away.
  void wait() => clock.elapse(AndroidPenInput.leaveWait);
  Offset picture = Offset.zero;
  bool granted = true;
  int asked = 0, takeovers = 0;
  final events = <Map<String, dynamic>>[];
  void Function(Map<String, dynamic>)? onSend;

  /// Each frame's phase, in order; what is not a pen frame by its event.
  List<String> get phases => [
    for (final event in events)
      event['event'] == 'pen'
          ? event['phase'] as String
          : event['event'] as String,
  ];
  List<Map<String, dynamic>> take() {
    final taken = events.toList();
    events.clear();
    return taken;
  }

  /// Every frame is one the relay takes.
  void wire() {
    for (final event in events) {
      expect(validPenInputMessage(event), isTrue, reason: '$event');
    }
  }
}

/// A test on a clock of its own: a pen that leaves is said to be away a
/// moment later.
void _test(String name, void Function(_Rig rig) body) => test(
  name,
  () => fakeAsync((clock) {
    final rig = _Rig()..clock = clock;
    body(rig);
    rig.input.reset();
    expect(clock.pendingTimers, isEmpty);
  }),
);

Map<String, Object> _exit({int device = 7, int time = 40}) => {
  'type': 'exit',
  'device': device,
  'kind': 'stylus',
  'timeMicros': time,
};

void main() {
  _test('a tap: in range, down, up, still in range, then away', (rig) {
    expect(rig.input.handle(_event('hover', time: 1)), isTrue);
    expect(rig.input.active, isTrue);
    expect(rig.input.contacting, isFalse);
    rig.input.handle(_event('down', time: 2, pressure: 0.4));
    expect(rig.input.contacting, isTrue);
    rig.input.handle(_event('move', time: 3, point: const Offset(22, 30)));
    rig.input.handle(_event('up', time: 4, point: const Offset(22, 30)));
    expect(rig.input.contacting, isFalse);
    expect(rig.input.active, isTrue, reason: 'still in range');
    rig.input.handle(_event('hover', time: 5, point: const Offset(40, 50)));
    rig.input.signal(_exit(time: 6));
    expect(rig.input.active, isFalse);
    // A pen that leaves may be back at once: said a moment later.
    expect(rig.phases.last, 'hover');
    rig.wait();
    rig.wire();
    expect(rig.events, [
      {'type': 'input', 'event': 'pen', 'phase': 'hover', 'x': 0.2, 'y': 0.3},
      {
        'type': 'input',
        'event': 'pen',
        'phase': 'down',
        'x': 0.2,
        'y': 0.3,
        'pressure': 0.4,
      },
      {
        'type': 'input',
        'event': 'pen',
        'phase': 'move',
        'x': 0.22,
        'y': 0.3,
        'pressure': 0.5,
      },
      {'type': 'input', 'event': 'pen', 'phase': 'up', 'x': 0.22, 'y': 0.3},
      {'type': 'input', 'event': 'pen', 'phase': 'hover', 'x': 0.4, 'y': 0.5},
      {'type': 'input', 'event': 'pen', 'phase': 'out', 'x': 0.4, 'y': 0.5},
    ]);
    // It is a pen from the first sample to the last: asked once.
    expect(rig.asked, 1);
    // Nothing of a mouse: no button was pressed.
    expect(rig.input.buttons, 0);
    rig.input.reset();
  });

  // The engine hands the device's word over at once and lets the touches that
  // Android gave before it wait: each comes as a task of its own.
  void waiting(_Rig rig, List<PointerEvent> touches) {
    for (final touch in touches) {
      Timer.run(() => rig.input.handle(touch));
    }
  }

  _test('the word that the pen left is heard behind the touches that wait: a '
      'drag ends where it was lifted, a tap is a tap', (rig) {
    rig.input.handle(_event('hover', time: 1));
    rig.input.handle(_event('down', time: 2));
    waiting(rig, [
      _event('move', time: 30, point: const Offset(60, 30)),
      _event('up', time: 31, point: const Offset(60, 30)),
    ]);
    rig.input.hear(_exit(time: 40));
    rig.wait();
    expect(rig.phases, ['hover', 'down', 'move', 'up', 'out']);
    expect(rig.events[3]['x'], 0.6);
    expect(rig.input.active, isFalse);
    rig.events.clear();
    rig.input.handle(_event('hover', time: 50));
    waiting(rig, [_event('down', time: 60), _event('up', time: 70)]);
    rig.input.hear(_exit(time: 80));
    rig.wait();
    expect(rig.phases, ['hover', 'down', 'up', 'out']);
    rig.wire();
  });

  _test('what comes after the pen left finds it gone, also when the word\'s '
      'own turn comes late', (rig) {
    // The engine holds a zero timer back while it draws, but no touch.
    PointerEvent finger(String type, int time) => _event(
      type,
      kind: PointerDeviceKind.touch,
      device: 1,
      pointer: 5,
      time: time,
    );
    rig.input.handle(_event('hover', time: 1));
    rig.input.hear(_exit(time: 40));
    expect(rig.input.handle(finger('down', 41)), isFalse);
    expect(rig.input.handle(finger('move', 42)), isFalse);
    expect(rig.input.handle(finger('up', 43)), isFalse);
    expect(rig.input.active, isFalse);
    // A finger that was there before the pen left is still the hand's.
    rig.input.handle(_event('hover', time: 50));
    rig.input.hear(_exit(time: 60));
    expect(rig.input.handle(finger('down', 55)), isTrue);
    rig.wait();
    expect(rig.input.handle(finger('up', 70)), isTrue);
    expect(rig.input.active, isFalse);
    // Another pen comes down at once.
    rig.input.handle(_event('hover', time: 80));
    rig.input.hear(_exit(time: 90));
    rig.input.handle(_event('down', time: 91, device: 8, pointer: 9));
    expect(rig.input.contacting, isTrue);
    rig.wait();
    expect(rig.input.contacting, isTrue, reason: 'the word was the first pen\'s');
    rig.input.handle(_event('up', time: 92, device: 8, pointer: 9));
    rig.wire();
  });

  _test('Android lets the pen leave before every contact: for the Host it '
      'stays in range from one tap to the next', (rig) {
    // What a real pen gives: the hover ends (the device's word, then
    // Flutter's), and the down follows at the same time.
    void comesDown(int time, {Offset point = const Offset(20, 30)}) {
      rig.input.signal(_exit(time: time));
      rig.input.handle(_event('removed', time: time, pointer: 0));
      rig.input.handle(_event('down', time: time, point: point));
    }

    rig.input.handle(_event('hover', time: 1000));
    comesDown(2000);
    expect(rig.input.contacting, isTrue);
    rig.input.handle(_event('move', time: 3000, point: const Offset(22, 30)));
    rig.input.handle(_event('up', time: 4000, point: const Offset(22, 30)));
    rig.input.handle(_event('hover', time: 5000, point: const Offset(22, 30)));
    rig.clock.elapse(const Duration(milliseconds: 150));
    comesDown(155000, point: const Offset(23, 31));
    rig.input.handle(_event('up', time: 156000, point: const Offset(23, 31)));
    rig.input.handle(_event('hover', time: 157000, point: const Offset(23, 31)));
    rig.clock.elapse(const Duration(seconds: 1));
    expect(rig.phases, [
      'hover',
      'down',
      'move',
      'up',
      'hover',
      'down',
      'up',
      'hover',
    ]);
    // The pen goes: nothing follows it, and it is away after the wait.
    rig.input.signal(_exit(time: 1200000));
    rig.input.handle(_event('removed', time: 1200000, pointer: 0));
    expect(rig.input.active, isFalse);
    rig.clock.elapse(
      AndroidPenInput.leaveWait - const Duration(milliseconds: 1),
    );
    expect(rig.phases.last, 'hover');
    rig.clock.elapse(const Duration(milliseconds: 1));
    expect(rig.phases.last, 'out');
    expect(rig.phases.where((phase) => phase == 'out'), hasLength(1));
    expect((rig.events.last['x'], rig.events.last['y']), (0.23, 0.31));
    rig.wire();
    expect(rig.clock.pendingTimers, isEmpty);
  });

  _test('Flutter\'s word that the hover ended before the device\'s is the '
      'same', (rig) {
    rig.input.handle(_event('hover', time: 1));
    rig.input.handle(_event('removed', time: 2, pointer: 0));
    rig.input.handle(_event('down', time: 2));
    // Heard after its down: not the end of the contact.
    rig.input.signal(_exit(time: 2));
    expect(rig.input.contacting, isTrue);
    rig.input.handle(_event('move', time: 3, point: const Offset(30, 30)));
    rig.input.handle(_event('up', time: 4, point: const Offset(30, 30)));
    rig.wait();
    expect(rig.phases, ['hover', 'down', 'move', 'up']);
    // A pen taken off the glass and out of range in one (the device says so
    // later than the down): the contact is cancelled.
    rig.take();
    rig.input.handle(_event('down', time: 5));
    rig.input.signal(_exit(time: 6));
    expect(rig.phases, ['down', 'cancel']);
    expect(rig.input.active, isFalse);
    rig.wait();
    expect(rig.phases, ['down', 'cancel']);
  });

  _test('a pen that left is away before anything else begins', (rig) {
    PointerEvent finger(int time) => PointerDownEvent(
      kind: PointerDeviceKind.touch,
      device: 0,
      pointer: 30,
      timeStamp: Duration(microseconds: time),
      position: const Offset(60, 60),
    );
    PointerEvent mouse(int time, {int buttons = kPrimaryMouseButton}) =>
        buttons == 0
        ? PointerHoverEvent(
            kind: PointerDeviceKind.mouse,
            device: 3,
            timeStamp: Duration(microseconds: time),
            position: const Offset(50, 50),
          )
        : PointerDownEvent(
            kind: PointerDeviceKind.mouse,
            device: 3,
            pointer: 20,
            timeStamp: Duration(microseconds: time),
            position: const Offset(50, 50),
            buttons: buttons,
          );
    // A finger: Windows would take it for a palm beside a pen in range.
    rig.input.handle(_event('hover', time: 1));
    rig.input.signal(_exit(time: 2));
    expect(rig.phases, ['hover']);
    expect(rig.input.handle(finger(3)), isFalse, reason: 'a real finger');
    expect(rig.phases, ['hover', 'out']);
    rig.wait();
    expect(rig.phases, ['hover', 'out'], reason: 'said once');
    rig.input.reset();
    rig.take();
    // A press of the mouse.
    rig.input.handle(_event('hover', time: 4));
    rig.input.signal(_exit(time: 5));
    expect(rig.input.handle(mouse(6)), isFalse);
    expect(rig.phases, ['hover', 'out']);
    rig.input.reset();
    rig.take();
    // A mouse that only moves waits for nothing and changes nothing.
    rig.input.handle(_event('hover', time: 7));
    rig.input.signal(_exit(time: 8));
    expect(rig.input.handle(mouse(9, buttons: 0)), isFalse);
    expect(rig.phases, ['hover']);
    rig.wait();
    expect(rig.phases, ['hover', 'out']);
    rig.take();
    // The other end of the pen is another tool, and a pen that the session
    // takes no more is a mouse: the first is away before either.
    rig.input.handle(_event('hover', time: 10));
    rig.input.signal(_exit(time: 11));
    rig.input.handle(
      _event('hover', time: 12, kind: PointerDeviceKind.invertedStylus),
    );
    expect(rig.phases, ['hover', 'out', 'hover']);
    expect(rig.events.last['eraser'], true);
    rig.input.signal({..._exit(time: 13), 'kind': 'invertedStylus'});
    rig.wait();
    rig.take();
    rig.input.handle(_event('hover', time: 14));
    rig.input.signal(_exit(time: 15));
    rig.granted = false;
    rig.input.handle(_event('down', time: 16));
    expect(rig.phases, ['hover', 'out', 'move', 'button']);
    rig.input.reset();
    rig.take();
    // A reset takes the pen away on the Host: nothing is said after it.
    rig.granted = true;
    rig.input.handle(_event('hover', time: 17));
    rig.input.signal(_exit(time: 18));
    rig.input.reset();
    rig.wait();
    expect(rig.phases, ['hover']);
    expect(rig.clock.pendingTimers, isEmpty);
    // Put down beside the picture right after it left: away all the same.
    rig.take();
    rig.input.handle(_event('hover', time: 19));
    rig.input.signal(_exit(time: 20));
    rig.input.handle(_event('down', time: 20, point: const Offset(500, 30)));
    expect(rig.phases, ['hover']);
    rig.wait();
    expect(rig.phases, ['hover', 'out']);
  });

  _test('a pen that comes straight down is in range by its down', (rig) {
    rig.input.handle(_event('down', time: 1));
    rig.input.handle(_event('up', time: 2));
    rig.input.signal(_exit(time: 3));
    rig.wait();
    expect(rig.phases, ['down', 'up', 'out']);
    rig.wire();
  });

  test('where the session takes no pen, and where the device does not say '
      'when the pen leaves, it is a mouse as before', () {
    final none = _Rig()..granted = false;
    none.input.handle(_event('down', time: 1));
    none.input.handle(_event('up', time: 2));
    expect(none.phases, ['move', 'button', 'move', 'button']);
    none.input.reset();

    final silent = _Rig(ready: false);
    silent.input.handle(_event('down', time: 1));
    silent.input.handle(_event('up', time: 2));
    expect(silent.phases, ['move', 'button', 'move', 'button']);
    expect(silent.asked, 0, reason: 'not even asked');
    expect(silent.input.active, isFalse);
  });

  _test('what began as a mouse ends as one, and the next pen is asked '
      'again', (rig) {
    rig.granted = false;
    rig.input.handle(_event('down', time: 1));
    rig.granted = true;
    rig.input.handle(_event('move', time: 2, point: const Offset(30, 30)));
    rig.input.handle(_event('up', time: 3, point: const Offset(30, 30)));
    rig.input.signal(_exit(time: 4));
    expect(rig.phases.contains('down'), isFalse);
    expect(rig.phases.where((phase) => phase == 'button'), hasLength(2));
    rig.take();
    rig.input.handle(_event('down', time: 5));
    expect(rig.phases, ['down']);
    // And the other way: a pen that began as one stays one.
    rig.granted = false;
    rig.input.handle(_event('up', time: 6));
    rig.input.signal(_exit(time: 7));
    rig.wait();
    expect(rig.phases, ['down', 'up', 'out']);
    expect(rig.asked, 2);
  });

  _test('pressure, tilt, the side button and the eraser end go with '
      'it', (rig) {
    rig.input.handle(
      _event(
        'hover',
        time: 1,
        buttons: kPrimaryStylusButton,
        tilt: math.pi / 6,
        orientation: 0,
      ),
    );
    rig.input.handle(
      _event(
        'down',
        time: 2,
        pressure: 0.25,
        buttons: kPrimaryStylusButton,
        tilt: math.pi / 6,
        orientation: -math.pi / 2,
      ),
    );
    rig.input.handle(_event('move', time: 3, pressure: 1.0));
    rig.input.handle(_event('up', time: 4));
    final frames = rig.take();
    // In range: no pressure, the button and the lean are known already.
    expect(frames[0]['phase'], 'hover');
    expect(frames[0].containsKey('pressure'), isFalse);
    expect(frames[0]['barrel'], true);
    expect(frames[0]['tiltX'] as double, closeTo(0, 1e-9));
    expect(frames[0]['tiltY'] as double, closeTo(30, 1e-9));
    expect(frames[1]['phase'], 'down');
    expect(frames[1]['pressure'], 0.25);
    expect(frames[1]['barrel'], true);
    expect(frames[1]['tiltX'] as double, closeTo(30, 1e-9));
    expect(frames[1]['tiltY'] as double, closeTo(0, 1e-9));
    // The button let go: not sent. The pen upright after it leaned: said,
    // for the Host keeps the lean of the last frame that named one.
    expect(frames[2], {
      'type': 'input',
      'event': 'pen',
      'phase': 'move',
      'x': 0.2,
      'y': 0.3,
      'pressure': 1.0,
      'tiltX': 0.0,
      'tiltY': 0.0,
    });
    expect(frames[3].containsKey('pressure'), isFalse, reason: 'lifted');
    expect((frames[3]['tiltX'], frames[3]['tiltY']), (0.0, 0.0));
    rig.input.signal(_exit(time: 5));
    rig.wait();
    rig.take();

    // The other end of the pen is another tool: it says so in every frame.
    const eraser = PointerDeviceKind.invertedStylus;
    rig.input.handle(_event('hover', time: 6, kind: eraser));
    rig.input.handle(_event('down', time: 7, kind: eraser));
    rig.input.handle(_event('up', time: 8, kind: eraser));
    expect(rig.events.map((event) => event['eraser']), [true, true, true]);
    // The second button of a pen has no meaning for a Windows pen.
    rig.take();
    rig.input.handle(
      _event('hover', time: 9, kind: eraser, buttons: kSecondaryStylusButton),
    );
    expect(rig.events.single.containsKey('barrel'), isFalse);
    rig.wire();
    rig.input.reset();
  });

  test('below Android 14 the pen is sent without a lean: it came the wrong '
      'way round there', () {
    for (final ready in const [
      {'type': 'ready', 'protocol': 'pen-signals-v1', 'api': 31},
      {'type': 'ready', 'protocol': 'pen-signals-v1', 'api': 33},
      // A device that does not say its Android.
      {'type': 'ready', 'protocol': 'pen-signals-v1'},
    ]) {
      final rig = _Rig(ready: false);
      rig.input.signal(ready);
      rig.input.handle(_event('hover', time: 1, tilt: math.pi / 6));
      rig.input.handle(
        _event('down', time: 2, pressure: 0.25, tilt: math.pi / 6),
      );
      rig.input.handle(_event('move', time: 3, pressure: 0.5));
      rig.input.handle(_event('up', time: 4));
      expect(rig.phases, ['hover', 'down', 'move', 'up'], reason: '$ready');
      for (final frame in rig.events) {
        expect(frame.containsKey('tiltX'), isFalse, reason: '$ready');
        expect(frame.containsKey('tiltY'), isFalse, reason: '$ready');
      }
      // The rest of the pen goes as it is.
      expect(rig.events[1]['pressure'], 0.25);
      rig.wire();
      rig.input.reset();
    }
    // From 14 on it leans.
    final rig = _Rig(ready: false);
    rig.input.signal(const {
      'type': 'ready',
      'protocol': 'pen-signals-v1',
      'api': 34,
    });
    rig.input.handle(_event('hover', time: 1, tilt: math.pi / 6));
    expect(rig.events.single['tiltY'] as double, closeTo(30, 1e-9));
    rig.input.reset();
    // A word of another shape is none.
    final none = _Rig(ready: false);
    none.input.signal(const {
      'type': 'ready',
      'protocol': 'pen-signals-v1',
      'api': '34',
    });
    none.input.handle(_event('down', time: 1));
    expect(none.phases, ['move', 'button'], reason: 'a mouse');
    none.input.reset();
  });

  test('a device without a pressure range sends none', () {
    final rig = _Rig();
    rig.input.handle(
      PointerDownEvent(
        kind: PointerDeviceKind.stylus,
        device: 7,
        pointer: 10,
        timeStamp: const Duration(microseconds: 1),
        position: const Offset(20, 30),
      ),
    );
    expect(rig.events.single.containsKey('pressure'), isFalse);
    rig.input.reset();
  });

  test('two taps beside each other stay where the pen came down', () {
    // As a mouse the second tap is pressed where the first was, for Windows
    // to take the two as a double click. A pen is not: Windows has its own
    // rule for a pen, and two dots of ink are two dots.
    final rig = _Rig();
    rig.input.handle(_event('down', time: 1000));
    rig.input.handle(_event('up', time: 2000));
    rig.input.handle(
      _event('down', time: 100000, point: const Offset(24, 33)),
    );
    rig.input.handle(_event('up', time: 101000, point: const Offset(24, 33)));
    final frames = rig.take();
    expect(frames.map((frame) => frame['phase']), ['down', 'up', 'down', 'up']);
    expect((frames[2]['x'], frames[2]['y']), (0.24, 0.33));
    expect((frames[3]['x'], frames[3]['y']), (0.24, 0.33));
    rig.input.reset();
  });

  _test('a contact that Android takes back is cancelled, not lifted', (rig) {
    rig.input.handle(_event('hover', time: 1));
    rig.input.handle(_event('down', time: 2));
    rig.input.handle(_event('move', time: 3, point: const Offset(40, 30)));
    final before = rig.takeovers;
    rig.input.handle(_event('cancel', time: 4, point: Offset.zero));
    expect(rig.phases, ['hover', 'down', 'move', 'cancel']);
    // Where the pen was, never an invented corner.
    expect((rig.events.last['x'], rig.events.last['y']), (0.4, 0.3));
    expect(rig.takeovers, before + 1, reason: 'what was queued is fenced off');
    expect(rig.input.active, isFalse);
    rig.wire();
    // By pointer alone, as Flutter cancels.
    rig.take();
    rig.input.handle(_event('down', time: 5));
    expect(rig.input.cancelPointer(10), isTrue);
    expect(rig.phases, ['down', 'cancel']);
    // A pen that only hovered leaves; nothing is cancelled.
    rig.take();
    rig.input.handle(_event('hover', time: 6));
    rig.input.handle(_event('removed', time: 7, pointer: 0));
    rig.wait();
    expect(rig.phases, ['hover', 'out']);
  });

  test('a mouse or a finger that takes over makes the pen leave', () {
    final rig = _Rig();
    rig.input.handle(_event('down', time: 1));
    rig.take();
    // A press of a mouse while the pen is down.
    final taken = rig.input.handle(
      PointerDownEvent(
        kind: PointerDeviceKind.mouse,
        device: 3,
        pointer: 20,
        timeStamp: const Duration(microseconds: 2),
        position: const Offset(50, 50),
        buttons: kPrimaryMouseButton,
      ),
    );
    expect(taken, isFalse, reason: 'the mouse goes its own way');
    // Leaving lifts it on the Host: one frame says both.
    expect(rig.phases, ['out']);
    expect(rig.input.active, isFalse);
    rig.wire();
  });

  test('a palm while the pen is in range is nothing', () {
    final rig = _Rig();
    rig.input.handle(_event('hover', time: 1));
    final palm = PointerDownEvent(
      kind: PointerDeviceKind.touch,
      device: 0,
      pointer: 30,
      timeStamp: const Duration(microseconds: 2),
      position: const Offset(60, 60),
    );
    expect(rig.input.handle(palm), isTrue, reason: 'swallowed');
    expect(rig.phases, ['hover']);
    expect(rig.input.active, isTrue);
    rig.input.reset();
  });

  _test('beside the picture: a hover leaves, a stroke stays at the '
      'edge', (rig) {
    rig.picture = const Offset(100, 0);
    // Over the bar beside the picture: no pen there.
    expect(rig.input.handle(_event('hover', time: 1)), isTrue);
    expect(rig.events, isEmpty);
    expect(rig.input.active, isFalse);
    // Onto the picture, and off it again.
    rig.input.handle(_event('hover', time: 2, point: const Offset(150, 50)));
    rig.input.handle(_event('hover', time: 3, point: const Offset(90, 50)));
    expect(rig.phases, ['hover', 'out']);
    expect((rig.events.last['x'], rig.events.last['y']), (0.5, 0.5));
    expect(rig.input.active, isFalse);
    rig.take();
    // A stroke that runs off the picture goes on along its edge.
    rig.input.handle(_event('down', time: 4, point: const Offset(110, 50)));
    rig.input.handle(_event('move', time: 5, point: const Offset(60, 70)));
    rig.input.handle(_event('up', time: 6, point: const Offset(60, 70)));
    expect(rig.phases, ['down', 'move', 'up']);
    expect((rig.events[1]['x'], rig.events[1]['y']), (0.0, 0.7));
    expect((rig.events[2]['x'], rig.events[2]['y']), (0.0, 0.7));
    rig.wire();
    rig.take();
    // A pen put down beside the picture is not on the desktop.
    rig.input.signal(_exit(time: 7));
    rig.wait();
    rig.take();
    rig.input.handle(_event('down', time: 8, point: const Offset(20, 30)));
    expect(rig.events, isEmpty);
    expect(rig.input.contacting, isFalse);
  });

  test('reset sends nothing: the view lets go on the Host itself', () {
    final rig = _Rig();
    rig.input.handle(_event('down', time: 1));
    rig.take();
    rig.input.reset();
    expect(rig.events, isEmpty);
    expect(rig.input.active, isFalse);
    // The rest of that contact is not a new one.
    rig.input.handle(_event('move', time: 2, point: const Offset(40, 30)));
    rig.input.handle(_event('up', time: 3, point: const Offset(40, 30)));
    expect(rig.phases.contains('down'), isFalse);
    expect(rig.phases.contains('move'), isFalse);
  });

  test('a send that ends the pen stops what follows', () {
    final rig = _Rig();
    rig.onSend = (event) {
      if (event['phase'] == 'down') rig.input.reset();
    };
    rig.input.handle(_event('down', time: 1));
    rig.input.handle(_event('move', time: 2, point: const Offset(40, 30)));
    expect(rig.phases, ['down']);
  });

  test('a pen that rests says it is still there', () {
    fakeAsync((clock) {
      final rig = _Rig();
      rig.input.handle(
        _event('hover', time: 1, buttons: kPrimaryStylusButton),
      );
      rig.take();
      clock.elapse(AndroidPenInput.stillHere - const Duration(milliseconds: 1));
      expect(rig.events, isEmpty);
      clock.elapse(const Duration(milliseconds: 1));
      // Where it was and as it was.
      expect(rig.take(), [
        {
          'type': 'input',
          'event': 'pen',
          'phase': 'hover',
          'x': 0.2,
          'y': 0.3,
          'barrel': true,
        },
      ]);
      // Held down: the contact goes on, with its pressure.
      rig.input.handle(_event('down', time: 2, pressure: 0.7));
      rig.take();
      clock.elapse(AndroidPenInput.stillHere);
      expect(rig.take(), [
        {
          'type': 'input',
          'event': 'pen',
          'phase': 'move',
          'x': 0.2,
          'y': 0.3,
          'pressure': 0.7,
        },
      ]);
      // Away: nothing more, and no timer left.
      rig.input.handle(_event('up', time: 3));
      rig.input.signal(_exit(time: 4));
      rig.take();
      clock.elapse(AndroidPenInput.leaveWait);
      expect(rig.take().single['phase'], 'out');
      clock.elapse(AndroidPenInput.stillHere * 3);
      expect(rig.events, isEmpty);
      expect(clock.pendingTimers, isEmpty);
      // Reset stops it as well.
      rig.input.handle(_event('hover', time: 5));
      rig.input.reset();
      rig.take();
      clock.elapse(AndroidPenInput.stillHere * 3);
      expect(rig.events, isEmpty);
      expect(clock.pendingTimers, isEmpty);
    });
  });

  test('a pen as a mouse keeps no timer', () {
    fakeAsync((clock) {
      final rig = _Rig()..granted = false;
      rig.input.handle(_event('hover', time: 1));
      rig.input.handle(_event('down', time: 2));
      expect(clock.pendingTimers, isEmpty);
      rig.input.reset();
    });
  });
}
