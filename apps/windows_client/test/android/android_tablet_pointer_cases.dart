part of 'android_session_view_test.dart';

// Uses the session view's fake relay and real pointer listener. Check both
// the local cursor hotspot and the coordinates sent to the desktop.
void _tabletPointerCases() {
  group('Tablet pointer fidelity', () {
    Future<_Harness> open(WidgetTester tester, {double dpr = 2}) => _open(
      tester,
      separatedCursor: true,
      physical: Size(1200 * dpr, 750 * dpr),
      devicePixelRatio: dpr,
      picture: const Size(1280, 720),
      source: const Size(2560, 1440),
    );

    AndroidCursorOverlay overlay(WidgetTester tester) =>
        tester.widget<AndroidCursorOverlay>(find.byType(AndroidCursorOverlay));

    void checkPosition(WidgetTester tester, _Harness h, Offset expected) {
      final sent = h.inputs.last;
      expect(sent['x'], closeTo(expected.dx, .0001));
      expect(sent['y'], closeTo(expected.dy, .0001));
      final painted = overlay(tester).cursor.position!;
      expect(painted.dx, closeTo(expected.dx, .0001));
      expect(painted.dy, closeTo(expected.dy, .0001));
    }

    testWidgets(
      'Hardware cursor follows a zoomed tablet when using a mouse, pen and pad',
      (tester) async {
        final h = await open(tester);
        try {
          final original = tester.getRect(_penPicture);
          await _pinchPicture(tester);
          final zoom = tester.getRect(_penPicture);
          expect(zoom.width, greaterThan(original.width));
          final at = original.center + const Offset(90, 60);
          final expected = Offset(
            (at.dx - zoom.left) / zoom.width,
            (at.dy - zoom.top) / zoom.height,
          );
          final mouse = await tester.createGesture(
            kind: PointerDeviceKind.mouse,
          );
          await mouse.down(at);
          await mouse.up();
          await _penDrain(tester);
          checkPosition(tester, h, expected);
          final pen = await tester.createGesture(
            kind: PointerDeviceKind.stylus,
          );
          await pen.down(at);
          await pen.up();
          await _penDrain(tester);
          checkPosition(tester, h, expected);
          await tester.sendEventToBinding(
            PointerScrollEvent(position: at, scrollDelta: const Offset(0, -12)),
          );
          await _penDrain(tester);
          expect(h.inputs.last['event'], 'wheel');
          checkPosition(tester, h, expected);
        } finally {
          await _close(tester);
        }
      },
    );

    testWidgets(
      'An unfinished finger hold cannot add a right click to a mouse drag',
      (tester) async {
        final h = await open(tester);
        try {
          final at = tester.getCenter(_penPicture);
          final finger = await tester.startGesture(at - const Offset(140, 0));
          final mouse = await tester.createGesture(
            kind: PointerDeviceKind.mouse,
          );
          await mouse.down(at);
          await tester.pump(const Duration(milliseconds: 550));
          await finger.up();
          await mouse.moveBy(const Offset(80, 0));
          await mouse.up();
          await _penDrain(tester);
          expect(h.sequence, ['L↓', 'L↑']);
          expect(h.inputs.last['x'], greaterThan(.5));
        } finally {
          await _close(tester);
        }
      },
    );

    for (final dpr in [1.25, 2.0, 3.0]) {
      testWidgets('Mouse and pen use the same hotspot at DPR $dpr', (
        tester,
      ) async {
        final h = await open(tester, dpr: dpr);
        try {
          final rect = tester.getRect(_penPicture);
          final at = rect.topLeft + Offset(.75 * rect.width, .25 * rect.height);
          const expected = Offset(.75, .25);
          expect(h.session.cursorSeparated, isTrue);
          expect(find.byType(AndroidCursorOverlay), findsOneWidget);
          expect(
            find.ancestor(
              of: find.byType(AndroidCursorOverlay),
              matching: find.byWidgetPredicate(
                (w) => w is MouseRegion && w.cursor == SystemMouseCursors.none,
              ),
            ),
            findsOneWidget,
          );
          final mouse = await tester.createGesture(
            kind: PointerDeviceKind.mouse,
          );
          await mouse.down(at);
          await mouse.up();
          await _penDrain(tester);
          checkPosition(tester, h, expected);
          final pen = await tester.createGesture(
            kind: PointerDeviceKind.stylus,
          );
          await pen.down(rect.center);
          await pen.moveTo(at);
          await pen.up();
          await _penDrain(tester);
          checkPosition(tester, h, expected);
          expect(h.sequence, ['L↓', 'L↑', 'L↓', 'L↑']);
        } finally {
          await _close(tester);
        }
      });
    }

    testWidgets('Trackpad handoff after cancellation admits another tablet gesture', (tester) async {
      final h = await open(tester);
      try {
        final at = tester.getCenter(_penPicture);
        await tester.sendEventToBinding(
          PointerPanZoomStartEvent(device: 7, pointer: 420, position: at),
        );
        await tester.sendEventToBinding(
          PointerPanZoomUpdateEvent(device: 7, pointer: 420, position: at, pan: const Offset(0, 8)),
        );
        tester.binding.cancelPointer(420);
        await tester.pump();
        final other = await tester.createGesture(kind: PointerDeviceKind.trackpad);
        await other.panZoomStart(at);
        await other.panZoomUpdate(at, pan: const Offset(0, -48));
        await other.panZoomEnd();
        await _penDrain(tester);
        expect(h.inputs.where((e) => e['event'] == 'wheel').map((e) => e['delta']), [20, -120]);
        expect(h.sequence, isEmpty);
      } finally {
        await _close(tester);
      }
    });

    testWidgets('Trackpad handoff on a tablet ignores duplicate wheel during pinch', (tester) async {
      final h = await open(tester);
      try {
        final at = tester.getCenter(_penPicture);
        Future<void> wheel(int device, double dy) => tester.sendEventToBinding(
          PointerScrollEvent(device: device, position: at, scrollDelta: Offset(0, dy)),
        );
        await tester.sendEventToBinding(
          PointerPanZoomStartEvent(device: 7, pointer: 420, position: at),
        );
        await tester.sendEventToBinding(
          PointerPanZoomUpdateEvent(device: 7, pointer: 420, position: at, scale: 1.2),
        );
        await wheel(7, -30);
        await wheel(8, 64);
        await tester.sendEventToBinding(
          PointerPanZoomEndEvent(device: 7, pointer: 420, position: at),
        );
        await wheel(7, -32);
        await _penDrain(tester);
        expect(h.inputs.where((e) => e['event'] == 'wheel').map((e) => e['delta']), [-120, 60]);
        expect(h.sequence, isEmpty);
      } finally {
        await _close(tester);
      }
    });

    testWidgets('Cancel with no coordinates releases at the last drag point', (
      tester,
    ) async {
      final h = await open(tester);
      try {
        final rect = tester.getRect(_penPicture);
        final mouse = await tester.createGesture(
          kind: PointerDeviceKind.mouse,
          pointer: 812,
        );
        await mouse.down(rect.center);
        await mouse.moveTo(rect.center + Offset(rect.width * .25, 0));
        await _penDrain(tester);
        checkPosition(tester, h, const Offset(.75, .5));
        await tester.sendEventToBinding(
          const PointerCancelEvent(
            device: 1,
            pointer: 812,
            kind: PointerDeviceKind.mouse,
          ),
        );
        await _penDrain(tester);
        expect(h.sequence, ['L↓', 'L↑']);
        checkPosition(tester, h, const Offset(.75, .5));
      } finally {
        await _close(tester);
      }
    });

    for (final kind in [PointerDeviceKind.mouse, PointerDeviceKind.stylus]) {
      testWidgets(
        'Flutter cancels only the owning ${kind.name} drag and permits the next click',
        (tester) async {
          final h = await open(tester);
          try {
            if (kind == PointerDeviceKind.stylus) {
              await _penSignal(tester, const {
                'type': 'ready',
                'protocol': 'pen-signals-v1',
              });
            }
            final rect = tester.getRect(_penPicture);
            final end = rect.center + Offset(rect.width * .25, 0);
            Future<void> down(int pointer, int ms) => tester.sendEventToBinding(
              PointerDownEvent(
                kind: kind,
                device: 71,
                pointer: pointer,
                buttons: kPrimaryButton,
                position: rect.center,
                timeStamp: Duration(milliseconds: ms),
              ),
            );
            await down(813, 10);
            await tester.sendEventToBinding(
              PointerMoveEvent(
                kind: kind,
                device: 71,
                pointer: 813,
                buttons: kPrimaryButton,
                position: end,
                timeStamp: const Duration(milliseconds: 20),
              ),
            );
            await _penDrain(tester);
            expect(h.sequence, ['L↓']);
            checkPosition(tester, h, const Offset(.75, .5));

            // A real second hit-test path, so its cancel reaches the listener.
            await tester.sendEventToBinding(
              PointerDownEvent(
                device: 9,
                pointer: 814,
                position: rect.center,
                timeStamp: const Duration(milliseconds: 21),
              ),
            );
            tester.binding.cancelPointer(814);
            await _penDrain(tester);
            expect(h.sequence, ['L↓']);
            tester.binding.cancelPointer(813);
            await _penDrain(tester);
            expect(h.sequence, ['L↓', 'L↑']);
            checkPosition(tester, h, const Offset(.75, .5));

            await down(815, 30);
            await tester.sendEventToBinding(
              PointerUpEvent(
                kind: kind,
                device: 71,
                pointer: 815,
                position: rect.center,
                timeStamp: const Duration(milliseconds: 40),
              ),
            );
            await _penDrain(tester);
            expect(h.sequence, ['L↓', 'L↑', 'L↓', 'L↑']);
            checkPosition(tester, h, const Offset(.5, .5));
          } finally {
            await _close(tester);
          }
        },
      );
    }

    testWidgets('Flutter can cancel a mouse retired by a pen without lifting the pen', (
      tester,
    ) async {
      final h = await open(tester);
      try {
        final at = tester.getCenter(_penPicture);
        final mouse = await tester.createGesture(
          kind: PointerDeviceKind.mouse,
          pointer: 816,
        );
        await mouse.down(at, timeStamp: const Duration(milliseconds: 1));
        await _penDrain(tester);
        final pen = await tester.createGesture(
          kind: PointerDeviceKind.stylus,
          pointer: 817,
        );
        await pen.down(at, timeStamp: const Duration(milliseconds: 2));
        await _penDrain(tester);
        expect(h.sequence, ['L↓', 'L↑', 'L↓']);
        tester.binding.cancelPointer(816);
        await _penDrain(tester);
        expect(h.sequence, ['L↓', 'L↑', 'L↓']);
        await pen.up(timeStamp: const Duration(milliseconds: 3));
        final next = await tester.createGesture(
          kind: PointerDeviceKind.mouse,
          pointer: 818,
        );
        await next.down(at, timeStamp: const Duration(milliseconds: 4));
        await next.up(timeStamp: const Duration(milliseconds: 5));
        await _penDrain(tester);
        expect(h.sequence, ['L↓', 'L↑', 'L↓', 'L↑', 'L↓', 'L↑']);
      } finally {
        await _close(tester);
      }
    });

    testWidgets('A drag follows the picture edge through the letterbox', (
      tester,
    ) async {
      final h = await open(tester);
      try {
        final rect = tester.getRect(_penPicture);
        final mouse = await tester.createGesture(kind: PointerDeviceKind.mouse);
        await mouse.down(rect.center);
        await mouse.moveTo(rect.bottomCenter + Offset(-rect.width * .25, 16));
        await _penDrain(tester);
        checkPosition(tester, h, const Offset(.25, 1));
        await mouse.up();
        await _penDrain(tester);
        expect(h.sequence, ['L↓', 'L↑']);
        checkPosition(tester, h, const Offset(.25, 1));
      } finally {
        await _close(tester);
      }
    });

    testWidgets('Beside the picture the desktop\'s cursor stays at its edge and '
        'no other pointer is shown there', (tester) async {
      final h = await open(tester);
      try {
        final rect = tester.getRect(_penPicture);
        expect(rect.top, greaterThan(20), reason: 'a letterbox to be in');
        MouseCursor? shown() =>
            RendererBinding.instance.mouseTracker.debugDeviceActiveCursor(1);
        final mouse = await tester.createGesture(
          kind: PointerDeviceKind.mouse,
          pointer: 1,
        );
        await mouse.addPointer(location: rect.center);
        await mouse.moveTo(rect.center + const Offset(8, 0));
        await _penDrain(tester);
        expect(shown(), SystemMouseCursors.none);
        // Up out of the picture to the first row of the screen.
        final above = Offset(rect.left + rect.width * .75, 0);
        await mouse.moveTo(above);
        await _penDrain(tester);
        checkPosition(tester, h, const Offset(.75, 0));
        expect(shown(), SystemMouseCursors.none);
        await mouse.down(above);
        await mouse.up();
        await _penDrain(tester);
        expect(h.sequence, ['L↓', 'L↑']);
        checkPosition(tester, h, const Offset(.75, 0));
        final below = Offset(rect.left + rect.width * .25, 749);
        await mouse.moveTo(below);
        await _penDrain(tester);
        checkPosition(tester, h, const Offset(.25, 1));
        await tester.sendEventToBinding(
          PointerScrollEvent(
            position: below,
            scrollDelta: const Offset(0, -12),
          ),
        );
        await _penDrain(tester);
        expect(h.inputs.last['event'], 'wheel');
        checkPosition(tester, h, const Offset(.25, 1));
        await mouse.removePointer();
      } finally {
        await _close(tester);
      }
    });

    testWidgets('Button changes on a move keep their order within one drag', (
      tester,
    ) async {
      final h = await open(tester);
      try {
        final at = tester.getCenter(_penPicture);
        await tester.sendEventToBinding(
          PointerDownEvent(
            kind: PointerDeviceKind.mouse,
            device: 79,
            pointer: 802,
            buttons: kPrimaryMouseButton,
            position: at,
          ),
        );
        for (final mask in [
          kPrimaryMouseButton | kSecondaryMouseButton,
          kSecondaryMouseButton,
        ]) {
          await tester.sendEventToBinding(
            PointerMoveEvent(
              kind: PointerDeviceKind.mouse,
              device: 79,
              pointer: 802,
              buttons: mask,
              position: at + const Offset(30, 0),
            ),
          );
        }
        await tester.sendEventToBinding(
          PointerUpEvent(
            kind: PointerDeviceKind.mouse,
            device: 79,
            pointer: 802,
            position: at + const Offset(50, 0),
          ),
        );
        await _penDrain(tester);
        expect(h.sequence, ['L↓', 'R↓', 'L↑', 'R↑']);
      } finally {
        await _close(tester);
      }
    });

    testWidgets('A stray finger cannot click or pull a hardware drag', (
      tester,
    ) async {
      final h = await open(tester);
      try {
        final at = tester.getCenter(_penPicture);
        final mouse = await tester.createGesture(kind: PointerDeviceKind.mouse);
        await mouse.down(at);
        final finger = await tester.startGesture(at + const Offset(120, 10));
        await tester.pump(const Duration(milliseconds: 550));
        await mouse.moveBy(const Offset(60, 0));
        await mouse.up();
        await finger.up();
        await tester.pump(const Duration(milliseconds: 350));
        expect(h.sequence, ['L↓', 'L↑']);
        expect(h.inputs.every((e) => (e['x'] as double) >= .499), isTrue);
        await tester.tapAt(at);
        await tester.pump(const Duration(milliseconds: 350));
        expect(h.sequence, ['L↓', 'L↑', 'L↓', 'L↑']);
      } finally {
        await _close(tester);
      }
    });

    testWidgets('Mouse hover and click cannot interrupt a finger drag', (
      tester,
    ) async {
      final h = await open(tester);
      try {
        final at = tester.getCenter(_penPicture);
        await tester.tapAt(at);
        await tester.pump(const Duration(milliseconds: 20));
        final finger = await tester.startGesture(at);
        await finger.moveBy(const Offset(100, 0));
        await _penDrain(tester);
        expect(h.sequence, ['L↓']);
        final mouse = await tester.createGesture(kind: PointerDeviceKind.mouse);
        await mouse.moveTo(at - const Offset(260, 0));
        await mouse.down(at - const Offset(260, 0));
        await mouse.up();
        await finger.up();
        await _penDrain(tester);
        expect(h.sequence, ['L↓', 'L↑']);
        expect(h.inputs.every((e) => (e['x'] as double) >= .499), isTrue);
      } finally {
        await _close(tester);
      }
    });
  });
}
