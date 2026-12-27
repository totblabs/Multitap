// direct-present-v1: when the stream's pictures may go straight to Windows. The layers here are Flutter's own, of the real
// session view; the media engine is a fixture, so nothing is shown by Windows.
import 'dart:async';
import 'dart:convert';
import 'dart:io';
import 'dart:ui' as ui;

import 'package:flutter/gestures.dart' show PointerDeviceKind;
import 'package:flutter/material.dart';
import 'package:flutter/rendering.dart' show OffsetLayer;
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/appearance_settings.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/direct_picture_media.dart';
import 'package:multitap_client/data/remote_session.dart';
import 'package:multitap_client/data/stream_stats_report.dart';
import 'package:multitap_client/ui/direct_picture.dart';
import 'package:multitap_client/ui/remote_view.dart';
import 'package:multitap_client/ui/themed_app.dart';

import 'display_remote_test.dart' show machine;
import 'remote_session_test.dart' show SessionSocket, packet;
import 'viewport_session_test.dart' show ResizeMedia, startInfo;

class DirectMedia extends ResizeMedia implements DirectPictureMedia {
  final said = <String>[];
  final grips = <DirectGripImage?>[];
  bool can = true, gripFails = false;
  @override
  Future<bool> direct(int texture, DirectPlace place, DirectGripImage? grip) async {
    said.add('direct $texture ${place.left},${place.top} ${place.width}x${place.height}');
    grips.add(grip);
    return can;
  }

  @override
  Future<void> directGrip(DirectGripImage? grip) async {
    said.add('grip');
    if (gripFails) throw PlatformException(code: 'grip');
    grips.add(grip);
  }

  @override
  Future<void> directLeave() async => said.add('leave');
}

/// The settle time, the toolbar's image (made outside the fake clock) and the call.
Future<void> settle(WidgetTester tester) async {
  await tester.pump(const Duration(milliseconds: 260));
  await pictured(tester);
}

/// The toolbar's image and its call.
Future<void> pictured(WidgetTester tester) async {
  await tester.runAsync(
    () => Future<void>.delayed(const Duration(milliseconds: 80)),
  );
  await tester.pump();
}

({Rect rect, Object? grip, Offset gripAt, Rect gripRect})? drawn(int texture) {
  final view = uncoveredPicture(DirectPictureRoot.layer!, texture);
  return view == null
      ? null
      : (
          rect: view.rect,
          grip: view.grip,
          gripAt: view.gripAt,
          gripRect: view.gripRect,
        );
}

void main() {
  group('what lies over the picture', () {
    Future<void> show(WidgetTester tester, List<Widget> children) =>
        tester.pumpWidget(
          DirectPictureRoot(
            child: Directionality(
              textDirection: TextDirection.ltr,
              child: Stack(
                fit: StackFit.expand,
                children: [
                  const ColoredBox(color: Color(0xFF102030)),
                  ...children,
                ],
              ),
            ),
          ),
        );
    const picture = Positioned(
      left: 10,
      top: 20,
      width: 300,
      height: 200,
      child: Texture(textureId: 7),
    );
    const red = ColoredBox(color: Color(0xFFFF0000));

    testWidgets('nothing', (tester) async {
      await show(tester, const [picture]);
      expect(drawn(7)!.rect, const Rect.fromLTWH(10, 20, 300, 200));
      expect(drawn(7)!.grip, isNull);
      expect(drawn(8), isNull, reason: 'another stream');
    });
    testWidgets('a box, wherever it is', (tester) async {
      await show(tester, const [
        picture,
        Positioned(left: 500, top: 500, width: 5, height: 5, child: red),
      ]);
      expect(drawn(7), isNull);
    });
    testWidgets('a box in a boundary of its own, and gone again', (tester) async {
      await show(tester, const [picture, RepaintBoundary(child: red)]);
      expect(drawn(7), isNull);
      await show(tester, const [picture, RepaintBoundary(child: SizedBox())]);
      expect(drawn(7), isNotNull);
    });
    testWidgets('a blur without anything in it', (tester) async {
      await show(tester, [
        picture,
        Positioned(
          left: 0,
          top: 0,
          width: 50,
          height: 50,
          child: ClipRect(
            child: BackdropFilter(
              filter: ui.ImageFilter.blur(sigmaX: 4, sigmaY: 4),
            ),
          ),
        ),
      ]);
      expect(drawn(7), isNull);
    });
    testWidgets('the handle alone', (tester) async {
      await show(tester, const [
        picture,
        Positioned(
          left: 100,
          top: 20,
          width: 80,
          height: 20,
          child: DirectPictureGrip(child: red),
        ),
      ]);
      // With its shadow.
      expect(drawn(7)!.gripRect, const Rect.fromLTWH(84, 4, 112, 52));
      await show(tester, const [
        picture,
        Positioned(
          left: 100,
          top: 20,
          width: 80,
          height: 20,
          child: Opacity(opacity: .5, child: DirectPictureGrip(child: red)),
        ),
      ]);
      expect(drawn(7), isNull, reason: 'a faded handle is not its image');
    });
    testWidgets('it says where in its box it draws', (tester) async {
      Future<void> at(Rect? part, [double reach = 0]) => show(tester, [
        picture,
        Positioned(
          left: 10,
          top: 20,
          width: 300,
          height: 200,
          child: DirectPictureGrip(
            part: part,
            reach: reach,
            child: const Stack(
              children: [
                Positioned(left: 40, top: 0, width: 80, height: 20, child: red),
              ],
            ),
          ),
        ),
      ]);
      await at(const Rect.fromLTWH(40, 0, 80, 20));
      expect(drawn(7)!.gripRect, const Rect.fromLTWH(50, 20, 80, 20));
      expect(drawn(7)!.gripAt, const Offset(10, 20));
      final layer = drawn(7)!.grip;
      // Only what it says is different: nothing is drawn anew for that.
      await at(const Rect.fromLTWH(40, 0, 80, 24), 6);
      expect(drawn(7)!.gripRect, const Rect.fromLTWH(44, 14, 92, 36));
      expect(drawn(7)!.grip, same(layer));
      await at(null);
      expect(drawn(7)!.gripRect, const Rect.fromLTWH(10, 20, 300, 200));
    });
    testWidgets('a handle under the picture is none', (tester) async {
      await show(tester, const [DirectPictureGrip(child: red), picture]);
      expect(drawn(7)!.grip, isNull);
    });
    testWidgets('the picture is not shown as it is', (tester) async {
      for (final wrap in <Widget Function(Widget)>[
        (child) => Opacity(opacity: .5, child: child),
        (child) => Transform.scale(
          scale: .5,
          child: RepaintBoundary(child: child),
        ),
        (child) => ClipRRect(
          borderRadius: BorderRadius.circular(9),
          child: child,
        ),
      ]) {
        await show(tester, [wrap(const Stack(children: [picture]))]);
        expect(drawn(7), isNull, reason: '${wrap(red).runtimeType}');
      }
    });
    testWidgets('a clip that cuts nothing, and one that does', (tester) async {
      await show(tester, const [
        ClipRect(child: Stack(children: [picture])),
      ]);
      expect(drawn(7), isNotNull);
      await show(tester, const [
        Positioned(
          left: 0,
          top: 0,
          width: 200,
          height: 200,
          child: ClipRect(
            child: OverflowBox(
              alignment: Alignment.topLeft,
              maxWidth: 400,
              maxHeight: 400,
              child: SizedBox(
                width: 400,
                height: 400,
                child: Stack(children: [picture]),
              ),
            ),
          ),
        ),
      ]);
      expect(drawn(7), isNull);
    });
    test('whole pixels only', () {
      expect(
        directPlace(const Rect.fromLTWH(0, 32, 984, 720), 1),
        (left: 0, top: 32, width: 984, height: 720),
      );
      expect(
        directPlace(const Rect.fromLTWH(8, 16, 1280, 720), 1.25),
        (left: 10, top: 20, width: 1600, height: 900),
      );
      expect(directPlace(const Rect.fromLTWH(.5, 0, 100, 100), 1), isNull);
      expect(directPlace(const Rect.fromLTWH(1, 0, 100, 100), 1.5), isNull);
      expect(directPlace(Rect.zero, 1), isNull);
    });
  });

  test('the record: counts of the window, and why it was given up', () {
    final tally = DirectPictureTally();
    expect(tally.take({'textureFrames': 5}), isNull, reason: 'a runner without it');
    Map<String, dynamic> stats(int frames, int entered, int late, [int failure = 0, int step = 0]) => {
      'directFrames': frames,
      'directEntered': entered,
      'directLate': late,
      'directFailure': failure,
      'directStep': step,
    };
    final window = StreamStatsWindow();
    void second(int at, Map<String, dynamic> stats) => window.add(
      StreamStatsSample(width: 1280, height: 720, decodedFps: 60, direct: tally.take(stats)),
      at * 1000000,
    );
    second(0, stats(40, 1, 0));
    second(1, stats(100, 1, 0));
    second(2, stats(130, 2, 1));
    // Another connection in the window: the counts go on.
    second(3, stats(142, 2, 1));
    var report = window.take(10000000)!;
    expect(report['directFrames'], 142);
    expect(report['directEntered'], 2);
    expect(report['directLate'], 1);
    expect(report.containsKey('directFailure'), isFalse);
    second(11, stats(142, 2, 1, 0x887a0005, 6));
    report = window.take(21000000)!;
    expect(report['directFrames'], 0);
    expect(report['directFailure'], 0x887a0005);
    expect(report['directStep'], 6);
    const keys = ['directFrames', 'directEntered', 'directLate', 'directFailure', 'directStep'];
    expect(streamStatsFields, containsAll(keys));
    final server = File('../../server/src/client-diagnostics.mjs').readAsStringSync();
    for (final key in keys) {
      expect(server, contains('$key: '), reason: 'the broker keeps $key');
    }
  });

  test('an engine starts only when Flutter shows the pictures again', () async {
    TestWidgetsFlutterBinding.ensureInitialized();
    const channel = MethodChannel('multitap/remote');
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    final calls = <String>[];
    var away = <bool>[];
    messenger.setMockMethodCallHandler(channel, (call) async {
      calls.add(call.method);
      return switch (call.method) {
        'start' => 41,
        'direct' => true,
        'directBack' => away.length > 1 ? away.removeAt(0) : away.single,
        _ => null,
      };
    });
    addTearDown(() => messenger.setMockMethodCallHandler(channel, null));
    final media = NativeRemoteMedia();
    const place = (left: 0, top: 0, width: 640, height: 360);
    expect(await media.start(640, 360), 41);
    expect(calls, ['start'], reason: 'nothing went straight to Windows yet');
    expect(await media.direct(41, place, null), isTrue);
    calls.clear();
    away = [false, false, true];
    expect(await media.restart(640, 360), 41);
    expect(calls, ['directBack', 'directBack', 'directBack', 'start']);
    calls.clear();
    expect(await media.restart(640, 360), 41);
    expect(calls, ['start'], reason: 'it is asked once');
    // A runner that never says so does not hold the start for ever.
    await media.direct(41, place, null);
    away = [false];
    calls.clear();
    final waited = Stopwatch()..start();
    expect(await media.restart(640, 360), 41);
    expect(waited.elapsedMilliseconds, inInclusiveRange(380, 2000));
    expect(calls.last, 'start');
  });

  group('the session view', () {
    late DirectMedia media;
    late SessionSocket socket;
    late RemoteSession session;
    Future<void> open(WidgetTester tester, {bool root = true}) async {
      tester.view.devicePixelRatio = 1;
      tester.view.physicalSize = const Size(1280, 720);
      addTearDown(tester.view.reset);
      final messenger =
          TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
      const window = MethodChannel('multitap/window');
      const events = MethodChannel('multitap/window/events');
      messenger.setMockMethodCallHandler(window, (_) async => false);
      messenger.setMockMethodCallHandler(events, (_) async => null);
      addTearDown(() {
        messenger.setMockMethodCallHandler(window, null);
        messenger.setMockMethodCallHandler(events, null);
      });
      socket = SessionSocket();
      media = DirectMedia();
      session = RemoteSession(
        connection: BrokerConnection(
          sessionId: 'direct-fixture',
          webSocketUrl: Uri.parse(
            'wss://fixture.invalid/api/v1/sessions/direct-fixture',
          ),
          epochMedia: true,
          viewportProvisioning: true,
        ),
        token: 'fixture-only-not-a-real-token',
        media: media,
        dialer: (_, _) async => socket,
      );
      // The window as the app makes it (main.dart).
      final app = ThemedApp(
        appearance: AppAppearance(),
        home: RemoteView(machine: machine(1), load: () async => session),
      );
      await tester.pumpWidget(root ? DirectPictureRoot(child: app) : app);
      await tester.pump();
      await tester.pump();
      socket.incoming.add(jsonEncode(startInfo));
      await tester.pump();
      await tester.pump();
      socket.incoming.add(packet());
      await tester.pump();
      await tester.pump();
      expect(media.packets, hasLength(1));
      // The first-connection hint and the like go away by themselves.
      await tester.pump(const Duration(seconds: 1));
    }

    Future<void> close(WidgetTester tester) async {
      await tester.pumpWidget(const SizedBox.shrink());
      unawaited(session.close());
      await tester.pump(const Duration(seconds: 3));
      await tester.pump();
      unawaited(media.events.close());
    }

    testWidgets('goes over with the toolbar, folded and open', (tester) async {
      await open(tester);
      try {
        await settle(tester);
        expect(media.said, ['direct 41 0,0 1280x720']);
        final grip = media.grips.single!;
        final handle = tester.getRect(find.byKey(const Key('session-tab')));
        expect(grip.top, 0);
        expect(grip.left, (handle.left - 16).floor());
        expect(grip.rgba.length, grip.width * grip.height * 4);
        // Premultiplied: opaque in the handle, clear in the corners, a shadow under it.
        int alpha(DirectGripImage grip, double x, double y) =>
            grip.rgba[((y.floor() - grip.top) * grip.width +
                        x.floor() -
                        grip.left) *
                    4 +
                3];
        expect(alpha(grip, handle.center.dx, 2), greaterThan(200));
        expect(
          alpha(grip, handle.center.dx, handle.bottom + 3),
          inInclusiveRange(1, 120),
        );
        expect(grip.rgba[grip.rgba.length - 1], 0);
        // The open bar goes along as well: Flutter does not draw again for it.
        await tester.tap(find.byKey(const Key('expand-session-toolbar')));
        await tester.pump();
        await pictured(tester);
        expect(media.said, ['direct 41 0,0 1280x720', 'grip']);
        final bar = tester.getRect(find.byKey(const Key('session-command-bar')));
        final fold = tester.getRect(find.byKey(const Key('session-toolbar-fold')));
        final wide = media.grips.last!;
        expect(wide.width, inInclusiveRange(bar.width + 60, bar.width + 80));
        expect(wide.height, lessThan(110), reason: 'not the whole window');
        expect(alpha(wide, bar.left + 20, 2), greaterThan(200));
        expect(alpha(wide, bar.right - 20, bar.bottom - 3), greaterThan(200));
        expect(alpha(wide, fold.center.dx, fold.bottom - 6), greaterThan(200));
        // A menu of it covers the picture; then the bar goes along again.
        await tester.tap(find.byKey(const Key('stream-menu-화면')));
        await tester.pump();
        await tester.pump(const Duration(milliseconds: 400));
        expect(find.byKey(const Key('session-screen-panel')), findsOneWidget);
        expect(media.said.last, 'leave');
        await settle(tester);
        expect(media.said.last, 'leave', reason: 'Flutter draws it');
        await tester.tapAt(const Offset(640, 700));
        await tester.pumpAndSettle();
        await settle(tester);
        expect(find.byKey(const Key('session-command-bar')), findsOneWidget);
        expect(media.said.last, 'direct 41 0,0 1280x720');
        expect(media.grips.last!.width, wide.width);
      } finally {
        await close(tester);
      }
    });
    testWidgets('all that the toolbar draws goes along, its shadow too', (
      tester,
    ) async {
      // (Tests draw shadows as plain boxes otherwise.)
      final plain = debugDisableShadows;
      debugDisableShadows = false;
      await open(tester);
      try {
        Future<void> look(String name) async {
          final view = drawn(41);
          expect(view, isNotNull, reason: name);
          final grip = view!.grip! as OffsetLayer;
          const width = 1280, height = 720;
          final rgba = await tester.runAsync(() async {
            final image = await grip.toImage(
              -view.gripAt & const Size(1280, 720),
            );
            final data = await image.toByteData(
              format: ui.ImageByteFormat.rawRgba,
            );
            image.dispose();
            return data!.buffer.asUint8List();
          });
          var inside = 0, outside = 0, most = 0;
          for (var y = 0; y < height; y++) {
            for (var x = 0; x < width; x++) {
              final alpha = rgba![(y * width + x) * 4 + 3];
              if (alpha == 0) continue;
              if (view.gripRect.contains(Offset(x + .5, y + .5))) {
                inside++;
              } else {
                outside++;
                if (alpha > most) most = alpha;
              }
            }
          }
          expect(inside, greaterThan(300), reason: name);
          expect(outside, 0, reason: '$name: up to $most of 255');
        }

        final mouse = await tester.createGesture(kind: PointerDeviceKind.mouse);
        await mouse.addPointer(location: const Offset(400, 500));
        addTearDown(mouse.removePointer);
        await tester.pump();
        await look('folded');
        await mouse.moveTo(
          tester.getCenter(find.byKey(const Key('session-tab'))),
        );
        await tester.pump();
        await look('folded, under the pointer');
        await mouse.moveTo(const Offset(400, 500));
        await tester.pump();
        await tester.tap(find.byKey(const Key('expand-session-toolbar')));
        await tester.pump();
        await look('open');
        await mouse.moveTo(
          tester.getCenter(find.byKey(const Key('session-command-bar'))),
        );
        await tester.pump();
        await look('open, under the pointer');
        // Moved to the side, as far as it goes.
        await mouse.moveTo(const Offset(400, 500));
        await tester.drag(
          find.byKey(const Key('drag-session-toolbar')),
          const Offset(900, 0),
          kind: PointerDeviceKind.mouse,
        );
        await tester.pump();
        expect(
          tester.getRect(find.byKey(const Key('session-command-bar'))).right,
          greaterThan(1200),
        );
        await look('open, at the side');
      } finally {
        await close(tester);
        debugDisableShadows = plain;
      }
    });
    testWidgets('the handle changes under the pointer; its tooltip covers', (
      tester,
    ) async {
      await open(tester);
      try {
        await settle(tester);
        expect(media.said, hasLength(1));
        final mouse = await tester.createGesture(kind: PointerDeviceKind.mouse);
        await mouse.addPointer(location: const Offset(400, 500));
        addTearDown(mouse.removePointer);
        await tester.pump();
        expect(media.said, hasLength(1), reason: 'a pointer over the picture');
        await mouse.moveTo(
          tester.getCenter(find.byKey(const Key('session-tab'))),
        );
        await tester.pump();
        await tester.runAsync(
          () => Future<void>.delayed(const Duration(milliseconds: 80)),
        );
        await tester.pump();
        expect(media.said.sublist(1), ['grip']);
        expect(
          media.grips.last!.rgba,
          isNot(equals(media.grips.first!.rgba)),
          reason: 'it is lit',
        );
        // Its tooltip lies over the picture: Flutter's until it is gone.
        await tester.pump(const Duration(milliseconds: 700));
        await tester.pump(const Duration(milliseconds: 60));
        await tester.pump();
        expect(media.said.last, 'leave');
        await mouse.moveTo(const Offset(400, 500));
        await tester.pumpAndSettle();
        await settle(tester);
        expect(media.said.last, 'direct 41 0,0 1280x720');
        expect(media.grips.last!.width, media.grips.first!.width);
      } finally {
        await close(tester);
      }
    });
    testWidgets('its image cannot go along: Flutter draws it, and then it goes over anew', (
      tester,
    ) async {
      await open(tester);
      try {
        await settle(tester);
        media.gripFails = true;
        await tester.tap(find.byKey(const Key('expand-session-toolbar')));
        // The toolbar has opened and draws nothing more; its image is still being made.
        await tester.pumpAndSettle();
        expect(tester.binding.hasScheduledFrame, isFalse);
        await tester.runAsync(
          () => Future<void>.delayed(const Duration(milliseconds: 80)),
        );
        // What waits for it goes on, without a frame.
        await tester.idle();
        expect(media.said, ['direct 41 0,0 1280x720', 'grip', 'leave']);
        expect(tester.binding.hasScheduledFrame, isTrue, reason: 'it looks again by itself');
        media.gripFails = false;
        await tester.pump();
        await settle(tester);
        expect(media.said.last, 'direct 41 0,0 1280x720');
        expect(media.grips.last!.width, greaterThan(media.grips.first!.width));
      } finally {
        await close(tester);
      }
    });
    testWidgets('a question covers it, and the end leaves', (tester) async {
      await open(tester);
      try {
        await settle(tester);
        expect(media.said, hasLength(1));
        final context = tester.element(find.byType(RemoteView));
        unawaited(
          showDialog<void>(
            context: context,
            builder: (_) => const AlertDialog(title: Text('?')),
          ),
        );
        await tester.pump();
        expect(media.said.last, 'leave', reason: 'with its first frame');
        await tester.pumpAndSettle();
        await settle(tester);
        expect(media.said, hasLength(2));
        Navigator.of(context).pop();
        // Not before the last of it has faded away.
        await tester.pump(const Duration(milliseconds: 20));
        expect(media.said, hasLength(2));
        await tester.pumpAndSettle();
        await settle(tester);
        expect(media.said.last, 'direct 41 0,0 1280x720');
        unawaited(session.close());
        for (var i = 0; i < 5; i++) {
          await tester.pump(const Duration(milliseconds: 50));
        }
        expect(media.said.last, 'leave');
      } finally {
        await close(tester);
      }
    });
    testWidgets('a window of another size: Flutter shows it scaled', (
      tester,
    ) async {
      await open(tester);
      try {
        await settle(tester);
        expect(media.said, hasLength(1));
        tester.view.physicalSize = const Size(1000, 700);
        await tester.pump();
        expect(media.said.last, 'leave');
        // Whole pixels or not, a picture that is drawn smaller is not asked for.
        tester.view.physicalSize = const Size(640, 360);
        await tester.pump();
        await settle(tester);
        expect(media.said, hasLength(2));
      } finally {
        await close(tester);
      }
    });
    testWidgets('not without the root, and not again when refused', (tester) async {
      await open(tester, root: false);
      try {
        await settle(tester);
        expect(media.said, isEmpty);
      } finally {
        await close(tester);
      }
      await open(tester);
      media.can = false;
      try {
        await settle(tester);
        expect(media.said, hasLength(1));
        await tester.tap(find.byKey(const Key('expand-session-toolbar')));
        await tester.pump();
        await settle(tester);
        expect(media.said, hasLength(1));
      } finally {
        await close(tester);
      }
    });
  });
}
