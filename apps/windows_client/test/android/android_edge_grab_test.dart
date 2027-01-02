// 가장자리 잡기 (edge-grab-v1) in 터치 mode: when a finger that rests asks the
// desktop for the line beside it, when that line lights up, what takes it and
// what stays an ordinary touch. Simulated fingers with a fake clock and a
// desktop that answers at once: no device or host.
import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_cursor.dart';
import 'package:multitap_client/android/android_edge_grab.dart';
import 'package:multitap_client/android/android_touch.dart';
import 'package:multitap_client/data/edge_grab.dart';
import 'package:multitap_client/ui/app_theme.dart';

const _mm = AndroidEdgeGrab.millimetre;

/// A picture of 1000 by 500 logical pixels at the top left.
class _Rig implements AndroidEdgeContacts {
  _Rig({this.answer, this.edges = true}) {
    view = AndroidPictureView.fit(
      const Rect.fromLTWH(0, 0, 1000, 500),
      const Size(1000, 500),
    );
    input = AndroidTouchInput(
      view: () => view,
      visible: () => view.area,
      onView: (next) => view = next,
      send: (event) => log.add('${event['event']}'),
      onCue: (cue, _) {
        cues.add(cue);
        counters.cue(cue);
      },
      mode: AndroidTouchMode.direct,
      contacts: () => this,
    );
  }
  late AndroidPictureView view;
  late final AndroidTouchInput input;
  final log = <String>[];
  final cues = <AndroidTouchCue>[];
  final counters = AndroidInputCounters();
  Size? reach;

  /// The line there, in logical pixels: (way, place across it). None: null.
  final (RemoteEdgeWay, double)? answer;
  @override
  final bool edges;
  @override
  bool available = true;
  Duration now = Duration.zero;

  @override
  void contact(int id, Offset point, AndroidContactPhase phase) => log.add(
    '$id ${phase.name} ${(point.dx * 1000).round()},${(point.dy * 500).round()}',
  );
  @override
  void takeEdge(int id) => log.add('$id take');
  @override
  void askEdge(int id, Offset point, Size reach) {
    log.add('$id ask');
    this.reach = reach;
    final there = answer;
    if (there != null) input.edge.line(line(id, there, point));
  }

  static RemoteEdgeLine line(int id, (RemoteEdgeWay, double) there, Offset at) {
    final (way, place) = there;
    return switch (way) {
      RemoteEdgeWay.upright => RemoteEdgeLine(
        id: id,
        at: Offset(place / 1000, at.dy),
        from: Offset(place / 1000, .1),
        to: Offset(place / 1000, .9),
      ),
      RemoteEdgeWay.level => RemoteEdgeLine(
        id: id,
        at: Offset(at.dx, place / 500),
        from: Offset(.1, place / 500),
        to: Offset(.9, place / 500),
      ),
      // The lower right corner of a window from 100, 50.
      RemoteEdgeWay.corner => RemoteEdgeLine(
        id: id,
        at: Offset(place / 1000, .8),
        from: const Offset(.1, .1),
        to: Offset(place / 1000, .8),
      ),
    };
  }
}

extension on WidgetTester {
  Future<void> wait(_Rig rig, int ms) async {
    rig.now += Duration(milliseconds: ms);
    await pump(Duration(milliseconds: ms));
  }

  /// From one place to another in steps of 8 ms.
  Future<Offset> go(_Rig rig, int id, Offset from, Offset to, int ms) async {
    final steps = (ms / 8).ceil();
    for (var n = 1; n <= steps; n++) {
      await wait(rig, 8);
      rig.input.move(id, Offset.lerp(from, to, n / steps)!, rig.now);
    }
    return to;
  }
}

const _from = Offset(412, 250);

void main() {
  test('the nearer, the sooner; a level line takes its time', () {
    expect(AndroidEdgeGrab.lightAfter(RemoteEdgeWay.upright, 0), 8);
    expect(AndroidEdgeGrab.lightAfter(RemoteEdgeWay.upright, 3 * _mm), 26);
    expect(AndroidEdgeGrab.lightAfter(RemoteEdgeWay.corner, _mm), 14);
    expect(AndroidEdgeGrab.lightAfter(RemoteEdgeWay.level, 0), 20);
    expect(AndroidEdgeGrab.lightAfter(RemoteEdgeWay.level, 2 * _mm), 28);
  });

  testWidgets('a finger beside an upright line: it lights up and goes along', (
    tester,
  ) async {
    final rig = _Rig(answer: (RemoteEdgeWay.upright, 400));
    rig.input.down(1, _from, rig.now);
    await tester.wait(rig, 30);
    expect(rig.log, ['1 down 412,250'], reason: 'an ordinary touch so far');
    await tester.wait(rig, 20);
    expect(rig.log.last, '1 ask');
    expect(rig.reach!.width, closeTo(3 * _mm / 1000, 1e-9));
    expect(rig.reach!.height, closeTo(2 * _mm / 500, 1e-9));
    expect(rig.input.edge.mark.value, isNull, reason: 'not yet lit');
    // 12 dp away: 80 ms and 60 more for each of its 1.9 mm.
    await tester.wait(rig, 130);
    expect(rig.input.edge.mark.value, isNull);
    await tester.wait(rig, 30);
    final lit = rig.input.edge.mark.value!;
    expect((lit.held, lit.at), (false, const Offset(.4, .5)));
    expect(rig.cues.last, AndroidTouchCue.edge);
    // A little movement is the finger's own, and Windows hears nothing of it.
    var at = await tester.go(rig, 1, _from, _from.translate(5, 0), 40);
    expect(rig.log, hasLength(2));
    // Across the line: the finger has it.
    at = await tester.go(rig, 1, at, _from.translate(40, 3), 240);
    expect(rig.log[2], '1 take');
    expect(rig.log[3], startsWith('1 move '), reason: 'then its place');
    expect(rig.log.where((l) => l.endsWith('take')), hasLength(1));
    expect(rig.cues, contains(AndroidTouchCue.edgeTake));
    final held = rig.input.edge.mark.value!;
    expect(held.held, isTrue);
    expect(held.at.dx, closeTo(.44, 1e-9), reason: 'as far as the finger went');
    expect(held.at.dy, .5, reason: 'across itself only');
    rig.input.up(1, at, rig.now);
    expect(rig.log.last, '1 up 452,253');
    expect(rig.cues.last, AndroidTouchCue.edgeEnd);
    expect(rig.input.edge.mark.value, isNull);
    expect(
      rig.counters.take(
        mode: AndroidTouchMode.direct,
        textInput: false,
        edgeGrab: true,
      )['edgeTaken'],
      isNull,
      reason: 'the session counts its questions; without one no row has it',
    );
    await tester.wait(rig, 2000);
  });

  testWidgets('what is no drag of a line stays an ordinary touch', (
    tester,
  ) async {
    // A swipe that begins at once never asks.
    var rig = _Rig(answer: (RemoteEdgeWay.upright, 400));
    rig.input.down(1, _from, rig.now);
    var at = await tester.go(rig, 1, _from, _from.translate(0, -60), 80);
    rig.input.up(1, at, rig.now);
    await tester.wait(rig, 2000);
    expect(rig.log.any((l) => l.contains('ask')), isFalse);
    expect(rig.log.last, '1 up 412,190');

    // A tap while the line is lit is a tap.
    rig = _Rig(answer: (RemoteEdgeWay.upright, 400));
    rig.input.down(1, _from, rig.now);
    await tester.wait(rig, 300);
    expect(rig.input.edge.mark.value, isNotNull);
    rig.input.up(1, _from, rig.now);
    expect(rig.log, ['1 down 412,250', '1 ask', '1 up 412,250']);
    expect(rig.input.edge.mark.value, isNull);

    // Along the line: a scroll beside it, from where the finger is by then.
    rig = _Rig(answer: (RemoteEdgeWay.upright, 400));
    rig.input.down(1, _from, rig.now);
    await tester.wait(rig, 300);
    at = await tester.go(rig, 1, _from, _from.translate(4, -60), 300);
    expect(rig.log.any((l) => l.endsWith('take')), isFalse);
    expect(rig.log[2], startsWith('1 move '));
    expect(rig.log.last, '1 move 416,190');
    expect(rig.cues, contains(AndroidTouchCue.edgePass));
    expect(rig.input.edge.mark.value, isNull);
    rig.input.up(1, at, rig.now);

    // A flick across it, fast from the first report on.
    rig = _Rig(answer: (RemoteEdgeWay.upright, 400));
    rig.input.down(1, _from, rig.now);
    await tester.wait(rig, 300);
    at = await tester.go(rig, 1, _from, _from.translate(80, 0), 40);
    expect(rig.log.any((l) => l.endsWith('take')), isFalse);
    expect(rig.log.last, '1 move 492,250');
    rig.input.up(1, at, rig.now);

    // A long press: the light goes out, and Windows keeps its contact.
    rig = _Rig(answer: (RemoteEdgeWay.upright, 400));
    rig.input.down(1, _from, rig.now);
    await tester.wait(rig, 1150);
    expect(rig.input.edge.mark.value, isNotNull);
    await tester.wait(rig, 60);
    expect(rig.input.edge.mark.value, isNull);
    await tester.go(rig, 1, _from, _from.translate(30, 0), 200);
    expect(rig.log.any((l) => l.endsWith('take')), isFalse);
    expect(rig.log.last, '1 move 442,250');
    rig.input.reset();

    // No line there, or a session without them.
    rig = _Rig();
    rig.input.down(1, _from, rig.now);
    await tester.wait(rig, 300);
    expect(rig.input.edge.mark.value, isNull);
    await tester.go(rig, 1, _from, _from.translate(30, 0), 200);
    expect(rig.log.any((l) => l.endsWith('take')), isFalse);
    rig.input.reset();
    rig = _Rig(answer: (RemoteEdgeWay.upright, 400), edges: false);
    rig.input.down(1, _from, rig.now);
    await tester.wait(rig, 300);
    expect(rig.log, ['1 down 412,250']);
    rig.input.reset();
  });

  testWidgets('a busy phone hands several steps over as one', (tester) async {
    // A finger that has rested beside the line, then these steps: after how
    // many ms, and how many mm across.
    Future<_Rig> go(List<(int, double)> steps) async {
      final rig = _Rig(answer: (RemoteEdgeWay.upright, 400));
      rig.input.down(1, _from, rig.now);
      await tester.wait(rig, 300);
      expect(rig.input.edge.mark.value, isNotNull);
      var at = _from;
      for (final (ms, mm) in steps) {
        await tester.wait(rig, ms);
        rig.input.move(1, at = at.translate(mm * _mm, 0), rig.now);
      }
      return rig;
    }

    bool took(_Rig rig) => rig.log.contains('1 take');
    bool passed(_Rig rig) => rig.cues.contains(AndroidTouchCue.edgePass);

    // 40 mm a second, seven steps of it at once: no faster than the others.
    var rig = await go([(100, .4), (8, .32), (8, .32), (56, 2.24)]);
    expect((took(rig), passed(rig)), (true, false));
    // The first step of all is such a one, or the start of a flick: nothing
    // is decided and nothing said to the desktop before the next one.
    rig = await go([(100, 2.5)]);
    expect(rig.log, ['1 down 412,250', '1 ask']);
    expect(rig.input.edge.mark.value!.held, isFalse);
    rig = await go([(100, 2.5), (8, .32)]);
    expect((took(rig), passed(rig)), (true, false));
    rig = await go([(100, 2.5), (8, 2.5)]);
    expect((took(rig), passed(rig)), (false, true));
    expect(rig.log.last, startsWith('1 move '));
    // It stands where it went, and only presses a little harder.
    rig = await go([(100, 2.5), (20, 0)]);
    expect((took(rig), passed(rig)), (true, false));
    // Lifted before anything was decided: the desktop hears where it was.
    rig = await go([(100, 2.5)]);
    rig.input.up(1, _from.translate(2.5 * _mm, 0), rig.now);
    expect(took(rig), isFalse);
    expect(rig.log.last, startsWith('1 up 428,'));
    // A screen that reports 60 times a second, 70 mm a second.
    rig = await go([(100, 1.17), (17, 1.17)]);
    expect((took(rig), passed(rig)), (true, false));
    await tester.wait(rig, 2000);
  });

  testWidgets('a level line and a corner', (tester) async {
    var rig = _Rig(answer: (RemoteEdgeWay.level, 244));
    rig.input.down(1, _from, rig.now);
    await tester.wait(rig, 200);
    expect(rig.input.edge.mark.value, isNull);
    await tester.wait(rig, 60);
    expect(rig.input.edge.mark.value!.at.dy, closeTo(.488, 1e-9));
    await tester.go(rig, 1, _from, _from.translate(2, 30), 240);
    expect(rig.log, contains('1 take'));
    expect(rig.input.edge.mark.value!.at.dy, closeTo(.548, 1e-9));
    rig.input.reset();

    rig = _Rig(answer: (RemoteEdgeWay.corner, 405));
    rig.input.down(1, const Offset(410, 396), rig.now);
    await tester.wait(rig, 200);
    expect(rig.input.edge.mark.value!.line.way, RemoteEdgeWay.corner);
    await tester.go(
      rig,
      1,
      const Offset(410, 396),
      const Offset(440, 420),
      240,
    );
    expect(rig.log, contains('1 take'));
    final at = rig.input.edge.mark.value!.at;
    expect(at.dx, closeTo(.435, 1e-9));
    expect(at.dy, closeTo(.848, 1e-9));
    rig.input.reset();
  });

  testWidgets('other fingers', (tester) async {
    // A second one before the line is taken: two ordinary touches, and the
    // first is where it is.
    var rig = _Rig(answer: (RemoteEdgeWay.upright, 400));
    rig.input.down(1, _from, rig.now);
    await tester.wait(rig, 300);
    var at = await tester.go(rig, 1, _from, _from.translate(5, 0), 24);
    rig.input.down(2, const Offset(600, 250), rig.now);
    expect(rig.log.sublist(2), ['1 move 417,250', '2 down 600,250']);
    expect(rig.input.edge.mark.value, isNull);
    rig.input.reset();

    // While one holds a line, a second does nothing and a third ends it: the
    // desktop puts the line back where it was.
    rig = _Rig(answer: (RemoteEdgeWay.upright, 400));
    rig.input.down(1, _from, rig.now);
    await tester.wait(rig, 300);
    at = await tester.go(rig, 1, _from, _from.translate(40, 0), 240);
    final before = rig.log.length;
    rig.input.down(2, const Offset(600, 250), rig.now);
    rig.input.move(2, const Offset(640, 250), rig.now);
    expect(rig.log, hasLength(before));
    rig.input.down(3, const Offset(700, 250), rig.now);
    expect(rig.log.sublist(before), ['1 cancel 452,250']);
    expect(rig.input.edge.mark.value, isNull);
    rig.input
      ..up(3, const Offset(700, 250), rig.now)
      ..up(2, const Offset(640, 250), rig.now)
      ..up(1, at, rig.now);
    expect(rig.log, hasLength(before + 1));
    await tester.wait(rig, 2000);
  });

  testWidgets('an answer that is late, or of a finger that is gone', (
    tester,
  ) async {
    final rig = _Rig();
    rig.input.down(1, _from, rig.now);
    await tester.wait(rig, 400);
    final line = _Rig.line(1, (
      RemoteEdgeWay.upright,
      400,
    ), const Offset(.4, .5));
    rig.input.edge.line(line);
    await tester.wait(rig, 20);
    expect(rig.input.edge.mark.value, isNotNull, reason: 'late, still resting');
    rig.input.up(1, _from, rig.now);
    rig.input.edge.line(line);
    await tester.wait(rig, 300);
    expect(rig.input.edge.mark.value, isNull);
    // The next finger has another number: a line of the former is not its.
    rig.input.down(2, _from, rig.now);
    await tester.wait(rig, 60);
    rig.input.edge.line(line);
    await tester.wait(rig, 300);
    expect(rig.input.edge.mark.value, isNull);
    rig.input.reset();
  });

  testWidgets('the light: the line, and a grip the finger does not hide', (
    tester,
  ) async {
    final rig = _Rig(answer: (RemoteEdgeWay.upright, 400));
    await tester.pumpWidget(
      MaterialApp(
        theme: buildAppTheme(brightness: Brightness.dark),
        home: AndroidEdgeLight(mark: rig.input.edge.mark, view: () => rig.view),
      ),
    );
    const light = Key('android-edge-light');
    expect(find.byKey(light), findsNothing);
    rig.input.down(1, _from, rig.now);
    await tester.wait(rig, 300);
    await tester.pump(const Duration(milliseconds: 100));
    final canvas = TestRecordingCanvas();
    final paint = tester.widget<CustomPaint>(find.byKey(light));
    paint.painter!.paint(canvas, const Size(1000, 500));
    List<Invocation> calls(Symbol name) => [
      for (final call in canvas.invocations)
        if (call.invocation.memberName == name) call.invocation,
    ];
    final line = calls(#drawLine).last.positionalArguments;
    expect(line[0], const Offset(400, 50));
    expect(line[1], const Offset(400, 450));
    final grip = calls(#translate).single.positionalArguments;
    expect(grip[0], 400);
    expect(
      (grip[1] as double) - _from.dy,
      lessThan(-50),
      reason: 'above the finger',
    );
    rig.input.up(1, _from, rig.now);
    await tester.pumpAndSettle();
    expect(find.byKey(light), findsNothing);
    await tester.pumpWidget(const SizedBox());
  });

  test('no cursor is drawn for the mouse that looks for a line', () {
    final cursor = AndroidCursorState();
    addTearDown(cursor.dispose);
    cursor.pointer(const Offset(.5, .5));
    expect(cursor.touched, isFalse);
    cursor.touch();
    expect(cursor.touched, isTrue);
    // This device moves the pointer itself again, even to the same place.
    cursor.pointer(const Offset(.5, .5));
    expect(cursor.touched, isFalse);
  });
}
