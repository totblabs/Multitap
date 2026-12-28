// Real Flutter pointer dispatch and RemoteSession ordering; media/socket are
// fixtures, so this is neither physical-key nor real-VM latency acceptance.
import 'dart:async';
import 'dart:convert';
import 'dart:ui' show ViewFocusDirection, ViewFocusEvent, ViewFocusState;

import 'package:flutter/foundation.dart' show debugDefaultTargetPlatformOverride;
import 'package:flutter/gestures.dart';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/file_drop.dart';
import 'package:multitap_client/data/remote_session.dart';
import 'package:multitap_client/data/session_windows.dart';
import 'package:multitap_client/data/windows_wheel.dart';
import 'package:multitap_client/ui/remote_view.dart';

import 'display_remote_test.dart' show machine;
import 'remote_session_test.dart' show SessionSocket, SessionMedia, packet;
import 'viewport_session_test.dart' show startInfo;

class _PointerMedia extends SessionMedia implements ReturningCaptureMedia {
  Completer<bool>? repeatedClaim;
  final claimReplies = <bool>[];
  Completer<void>? releaseReply;
  bool deferReleaseEvents = false;
  bool nativeHeld = false;
  int nativeGeneration = 0;
  int again = 0, used = 0;
  @override
  Future<bool> captureAgain() {
    again++;
    return capture(true);
  }
  @override
  Future<void> captureUsed() async => used++;
  // Windows' word that the window is no longer in front ends the capture.
  void leave() {
    nativeHeld = false;
    nativeGeneration++;
    events.add({'type': 'input.reset'});
    events.add({'type': 'capture.released', 'left': true});
  }
  @override
  Future<bool> capture(bool enabled) {
    final generation = ++nativeGeneration;
    if (!enabled) {
      captures.add(false);
      final held = nativeHeld;
      void emitRelease() {
        if (!held) return;
        nativeHeld = false;
        events.add({'type': 'input.reset'});
        events.add({'type': 'capture.released'});
      }
      final reply = releaseReply;
      if (deferReleaseEvents && reply != null) {
        return reply.future.then((_) {
          emitRelease();
          return false;
        });
      }
      emitRelease();
      return reply == null
          ? Future.value(false)
          : reply.future.then((_) => false);
    }
    final held = repeatedClaim;
    if (enabled && held != null) {
      captures.add(enabled);
      return held.future.then((accepted) {
        if (generation == nativeGeneration) nativeHeld = accepted;
        return accepted;
      });
    }
    if (enabled && claimReplies.isNotEmpty) {
      captures.add(enabled);
      nativeHeld = claimReplies.removeAt(0);
      return Future.value(nativeHeld);
    }
    nativeHeld = enabled;
    return super.capture(enabled);
  }

  @override
  Future<int> start(int width, int height) async {
    starts++;
    return 42;
  }
}

class PointerFixture {
  PointerFixture({this.horizontalWheel = false});
  final bool horizontalWheel;
  final socket = SessionSocket();
  final media = _PointerMedia();
  late final session = RemoteSession(
    connection: BrokerConnection(
      sessionId: 'pointer-fixture',
      horizontalWheel: horizontalWheel,
      webSocketUrl: Uri.parse('wss://fixture.invalid/api/v1/sessions/pointer'),
      epochMedia: true,
      viewportProvisioning: true,
    ),
    token: 'fixture-only-token',
    media: media,
    dialer: (_, _) async => socket,
  );
  Duration now = Duration.zero;
  late TestGesture mouse;

  List<Map<String, dynamic>> get inputs =>
      socket.sent.where((event) => event['type'] == 'input').toList();
  Rect bounds(WidgetTester tester) =>
      tester.getRect(find.byKey(const Key('remote-image-bounds')));
  Offset point(WidgetTester tester, double x, double y) {
    final rect = bounds(tester);
    return rect.topLeft + Offset(rect.width * x, rect.height * y);
  }

  /// What goes out for [point]: the share of the way from the picture's first
  /// pixel to its last one (one pixel per logical pixel).
  ({double x, double y}) share(WidgetTester tester, double x, double y) {
    final size = bounds(tester).size;
    return (
      x: (size.width * x).round() / (size.width - 1),
      y: (size.height * y).round() / (size.height - 1),
    );
  }

  Future<void> mount(WidgetTester tester, {
    String key = 'pointer-view',
    bool claim = true,
    bool childWindow = false,
    bool batchedFirstFrame = false,
    bool firstFrame = true,
    double ratio = 1,
    FileDropSource? fileDrop,
  }) async {
    tester.view.devicePixelRatio = ratio;
    tester.view.physicalSize = const Size(1280, 720);
    addTearDown(tester.view.resetPhysicalSize);
    addTearDown(tester.view.resetDevicePixelRatio);
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    const window = MethodChannel('multitap/window');
    const events = MethodChannel('multitap/window/events');
    messenger.setMockMethodCallHandler(window, (_) async => false);
    messenger.setMockMethodCallHandler(events, (_) async => null);
    await tester.pumpWidget(
      MaterialApp(
        home: RemoteView(
          key: ValueKey(key),
          machine: machine(1),
          load: () async => session,
          pointerElapsed: () => now,
          fileDrop: fileDrop,
          windowActions: childWindow
              ? SessionWindowActions(closeWindow: () async {})
              : null,
        ),
      ),
    );
    await tester.pump();
    await tester.pump();
    socket.incoming.add(jsonEncode(startInfo));
    if (!batchedFirstFrame) {
      await tester.pump();
      await tester.pump();
    }
    if (!firstFrame) return;
    socket.incoming.add(packet());
    await tester.pump();
    await tester.pump();
    if (childWindow) {
      // The production child claims input after its automatic viewport settle,
      // rather than losing that claim to the pending 250ms resize release.
      expect(media.captures.where((enabled) => enabled), isEmpty);
      await tester.pump(const Duration(milliseconds: 250));
      await tester.pump();
      await tester.pump();
    }
    mouse = await tester.createGesture(kind: PointerDeviceKind.mouse);
    await mouse.addPointer(location: point(tester, .1, .6));
    if (!claim) return;
    await mouse.down(point(tester, .1, .6));
    await tester.pump();
    await tester.pump();
    await mouse.up();
    await tester.pump();
    expect(session.captured, isTrue);
    socket.sent.clear();
  }

  Future<void> advance(WidgetTester tester, int milliseconds) async {
    final duration = Duration(milliseconds: milliseconds);
    now += duration;
    await tester.pump(duration);
  }

  Future<void> queue(WidgetTester tester) async {
    await mouse.moveTo(point(tester, .2, .6));
    await mouse.moveTo(point(tester, .7, .6));
  }

  Future<void> close(WidgetTester tester) async {
    await tester.pumpWidget(const SizedBox.shrink());
    unawaited(session.close());
    await tester.pump(const Duration(seconds: 3));
    await tester.pump();
    unawaited(media.events.close());
  }
}

void main() {
  for (final enabled in [true, false]) {
    testWidgets('Trackpad scroll preserves distance, axis and position (horizontal $enabled)', (tester) async {
      final fixture = PointerFixture(horizontalWheel: enabled);
      await fixture.mount(tester);
      try {
        final pad = await tester.createGesture(kind: PointerDeviceKind.trackpad);
        final point = fixture.point(tester, .7, .5);
        await pad.panZoomStart(point);
        for (var i = 1; i <= 96; ++i) {
          await pad.panZoomUpdate(point, pan: Offset(.1, -i / 2));
        }
        await pad.panZoomEnd();
        final wheels = fixture.inputs.where((e) => e['event'] == 'wheel').toList();
        expect(wheels, isNotEmpty);
        expect(wheels.fold<int>(0, (sum, e) => sum + (e['delta'] as int)), -120);
        final place = fixture.share(tester, .7, .5);
        for (final event in wheels) {
          expect(event['x'], closeTo(place.x, 1e-9));
          expect(event['y'], closeTo(place.y, 1e-9));
          expect(event.containsKey('horizontal'), isFalse);
          expect(event['delta'], inInclusiveRange(-5, -1));
        }
        fixture.socket.sent.clear();
        await pad.panZoomStart(point);
        await pad.panZoomUpdate(point, pan: const Offset(-48, 1));
        await pad.panZoomEnd();
        final horizontal = fixture.inputs.where((e) => e['event'] == 'wheel');
        if (enabled) {
          expect(horizontal.single['horizontal'], true);
          expect(horizontal.single['delta'], 120);
        } else {
          expect(fixture.inputs, isEmpty);
        }
      } finally {
        await fixture.close(tester);
      }
    });
  }

  testWidgets('Trackpad handoff on a PC suppresses a duplicate wheel until a pinch ends', (tester) async {
    final fixture = PointerFixture(horizontalWheel: true);
    await fixture.mount(tester);
    try {
      final point = fixture.point(tester, .4, .6);
      Future<void> wheel(int device, double dy) => tester.sendEventToBinding(
        PointerScrollEvent(device: device, position: point, scrollDelta: Offset(0, dy)),
      );
      await tester.sendEventToBinding(
        PointerPanZoomStartEvent(device: 4, pointer: 397, position: point),
      );
      await tester.sendEventToBinding(
        PointerPanZoomUpdateEvent(device: 4, pointer: 397, position: point, scale: 1.3),
      );
      await wheel(4, -40);
      await wheel(5, 40);
      await tester.sendEventToBinding(
        PointerPanZoomEndEvent(device: 4, pointer: 397, position: point),
      );
      await wheel(4, -40);
      expect(fixture.inputs.where((e) => e['event'] == 'wheel').map((e) => e['delta']), [-120, 120]);
    } finally {
      await fixture.close(tester);
    }
  });

  testWidgets('A fine wheel reaches the desktop at its own size, not a notch a message', (tester) async {
    WindowsWheel.multiplier = 100;
    addTearDown(() => WindowsWheel.multiplier = null);
    final fixture = PointerFixture(horizontalWheel: true);
    await fixture.mount(tester, ratio: 1.5);
    try {
      final point = fixture.point(tester, .4, .6);
      // What Flutter's Windows engine makes of a message of `units`: units /
      // 120 notches of 100 pixels, over the view's pixel ratio of 1.5.
      Future<void> wheel(int units, {bool horizontal = false}) {
        final pixels = units / 120 * 100 / 1.5;
        return tester.sendEventToBinding(
          PointerScrollEvent(
            position: point,
            scrollDelta: horizontal ? Offset(pixels, 0) : Offset(0, -pixels),
          ),
        );
      }

      for (var i = 0; i < 4; i++) {
        await wheel(30);
      }
      await wheel(-120);
      await wheel(-15, horizontal: true);
      final wheels = fixture.inputs.where((e) => e['event'] == 'wheel').toList();
      expect(wheels.map((e) => e['delta']), [30, 30, 30, 30, -120, -15]);
      expect(wheels.map((e) => e['horizontal']), [null, null, null, null, null, true]);
    } finally {
      await fixture.close(tester);
    }
  });

  for (final dragging in [false, true]) {
    testWidgets(
      'Trackpad cancellation preserves PC capture (mouse dragging $dragging)',
      (tester) async {
        final fixture = PointerFixture();
        await fixture.mount(tester);
        try {
          final point = fixture.point(tester, .4, .6);
          await tester.sendEventToBinding(
            PointerPanZoomStartEvent(device: 4, pointer: 397, position: point),
          );
          if (dragging) {
            await fixture.mouse.down(point);
            await tester.pump();
          }
          tester.binding.cancelPointer(397);
          await tester.pump();
          expect(fixture.session.captured, isTrue);
          expect(fixture.socket.sent.where((e) => e['type'] == 'input.reset'), isEmpty);
          if (dragging) {
            await fixture.mouse.moveTo(fixture.point(tester, .8, .5));
            await fixture.mouse.up();
            await tester.pump();
            final buttons = fixture.inputs.where((e) => e['event'] == 'button');
            expect(buttons.map((e) => e['down']), [true, false]);
            expect(buttons.last['x'], closeTo(fixture.share(tester, .8, .5).x, 1e-9));
          }
          await tester.sendEventToBinding(
            PointerScrollEvent(device: 4, position: point, scrollDelta: const Offset(0, -20)),
          );
          expect(fixture.inputs.last['delta'], 120);
        } finally {
          await fixture.close(tester);
        }
      },
    );
  }


  testWidgets('Trackpad pinch, cancelled input and a late update never leak scroll', (tester) async {
    final fixture = PointerFixture(horizontalWheel: true);
    await fixture.mount(tester);
    try {
      final pad = await tester.createGesture(kind: PointerDeviceKind.trackpad);
      final point = fixture.point(tester, .4, .6);
      await pad.panZoomStart(point);
      await pad.panZoomUpdate(point, pan: const Offset(0, 1));
      await pad.panZoomUpdate(point, pan: const Offset(0, 12), scale: 1.3);
      await pad.panZoomUpdate(point, pan: const Offset(0, 20));
      await pad.panZoomEnd();
      expect(fixture.inputs, isEmpty);
      await pad.panZoomStart(point);
      await pad.panZoomUpdate(point, pan: const Offset(0, 12));
      expect(fixture.inputs.last['delta'], 30);
      await fixture.session.capture(false);
      await tester.pump();
      await fixture.session.capture(true);
      await tester.pump();
      fixture.socket.sent.clear();
      await pad.panZoomUpdate(point, pan: const Offset(0, 45));
      await pad.panZoomEnd();
      expect(fixture.inputs, isEmpty);
    } finally {
      await fixture.close(tester);
    }
  });

  testWidgets('Horizontal wheel on a supported Host and no zero wheel on either axis', (tester) async {
    final fixture = PointerFixture(horizontalWheel: true);
    await fixture.mount(tester);
    try {
      for (final delta in [Offset.zero, const Offset(-100, 0)]) {
        await tester.sendEventToBinding(PointerScrollEvent(
          position: fixture.point(tester, .6, .7),
          scrollDelta: delta,
        ));
      }
      final wheel = fixture.inputs.where((e) => e['event'] == 'wheel').single;
      expect(wheel['horizontal'], true);
      expect(wheel['delta'], -120);
    } finally {
      await fixture.close(tester);
    }
  });

  testWidgets('A ready session window accepts keyboard input without a picture click', (tester) async {
    final fixture = PointerFixture();
    try {
      await fixture.mount(tester, claim: false, childWindow: true);
      await tester.pump();
      expect(fixture.session.captured, isTrue);
      expect(fixture.media.captures.where((enabled) => enabled), hasLength(1));
      fixture.media.events.add({'type': 'input', 'event': 'key', 'vk': 0x41, 'scan': 30, 'down': true, 'extended': false});
      await tester.pump();
      expect(fixture.inputs.where((event) => event['event'] == 'key').map((event) => event['vk']), [0x41]);
    } finally {
      await fixture.close(tester);
    }
  });

  testWidgets('Batched stream metadata and first frame still claim after viewport discovery in the next build', (tester) async {
    final fixture = PointerFixture();
    try {
      await fixture.mount(tester, claim: false, childWindow: true, batchedFirstFrame: true);
      await tester.pump();
      expect(fixture.session.captured, isTrue);
      expect(fixture.media.captures.where((enabled) => enabled), hasLength(1));
      expect(fixture.media.nativeHeld, isTrue);
    } finally {
      await fixture.close(tester);
    }
  });

  testWidgets('Initial native foreground refusal retries finitely and explicit focus release retires it', (tester) async {
    final fixture = PointerFixture();
    fixture.media.claimReplies.addAll([false, false, true]);
    try {
      await fixture.mount(tester, claim: false, childWindow: true);
      await tester.pump();
      expect(fixture.session.captured, isFalse);
      expect(fixture.media.captures.where((enabled) => enabled), hasLength(1));
      await tester.pump(const Duration(milliseconds: 150));
      expect(fixture.media.captures.where((enabled) => enabled), hasLength(2));
      FocusManager.instance.primaryFocus?.unfocus();
      await tester.pump();
      await tester.pump(const Duration(seconds: 1));
      expect(fixture.media.captures.where((enabled) => enabled), hasLength(2));
      expect(fixture.session.captured, isFalse);
    } finally {
      await fixture.close(tester);
    }
  });

  for (final accepted in [true, false]) {
    testWidgets('Initial native activation is bounded to three attempts, final accepted=$accepted', (tester) async {
      final fixture = PointerFixture();
      fixture.media.claimReplies.addAll([false, false, accepted, true]);
      try {
        await fixture.mount(tester, claim: false, childWindow: true);
        await tester.pump();
        expect(fixture.media.captures.where((enabled) => enabled), hasLength(1));
        await tester.pump(const Duration(milliseconds: 150));
        await tester.pump();
        expect(fixture.media.captures.where((enabled) => enabled), hasLength(2));
        await tester.pump(const Duration(milliseconds: 150));
        await tester.pump();
        expect(fixture.media.captures.where((enabled) => enabled), hasLength(3), reason: 'closed=${fixture.session.closed}, ready=${fixture.session.frameReady}, resizing=${fixture.session.resizing}, focus=${FocusManager.instance.primaryFocus}');
        await tester.pump(const Duration(seconds: 2));
        expect(fixture.media.captures.where((enabled) => enabled), hasLength(3));
        expect(fixture.session.captured, accepted);
        expect(fixture.media.claimReplies, [true]);
      } finally {
        await fixture.close(tester);
      }
    });
  }

  for (final loss in ['background', 'local-dialog']) {
    testWidgets('Initial keyboard retry cannot reclaim after $loss', (tester) async {
      final fixture = PointerFixture();
      fixture.media.claimReplies.addAll([false, true]);
      try {
        await fixture.mount(tester, claim: false, childWindow: true);
        await tester.pump();
        expect(fixture.media.captures.where((enabled) => enabled), hasLength(1));
        if (loss == 'background') {
          tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
        } else {
          final context = tester.element(find.byType(RemoteView));
          unawaited(showDialog<void>(context: context, builder: (_) => const AlertDialog(title: Text('Local settings'), content: TextField(autofocus: true))));
        }
        await tester.pump();
        await tester.pump(const Duration(seconds: 2));
        expect(fixture.media.captures.where((enabled) => enabled), hasLength(1));
        expect(fixture.session.captured, isFalse);
        if (loss == 'background') {
          tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
          await tester.pump();
          await tester.pump(const Duration(seconds: 1));
          expect(fixture.media.captures.where((enabled) => enabled), hasLength(2), reason: 'in front again, and nobody gave the keyboard back');
          expect(fixture.session.captured, isTrue);
        }
      } finally {
        await fixture.close(tester);
      }
    });
  }

  // come-back-keys-v1.
  int claims(PointerFixture fixture) => fixture.media.captures.where((enabled) => enabled).length;
  void lifecycle(WidgetTester tester, List<AppLifecycleState> states) => states.forEach(tester.binding.handleAppLifecycleStateChanged);
  void viewFocus(WidgetTester tester, ViewFocusState state) => tester.binding.handleViewFocusChanged(
    ViewFocusEvent(viewId: tester.view.viewId, state: state, direction: ViewFocusDirection.undefined));
  for (final way in ['as Windows tells it', 'told by the app state first', 'minimized']) {
    testWidgets('A window in front again has the keyboard it was left with: $way', (tester) async {
      final fixture = PointerFixture();
      try {
        await fixture.mount(tester, claim: false, childWindow: true);
        await tester.pump();
        expect(fixture.session.captured, isTrue);
        final before = claims(fixture);
        // The end of the capture, the focus of the view, and in a later turn the app's state.
        Future<void> leave() async {
          fixture.media.leave();
          await tester.pump(Duration.zero);
          expect(fixture.session.captured, isFalse);
          viewFocus(tester, ViewFocusState.unfocused);
          await tester.pump(Duration.zero);
        }
        if (way == 'as Windows tells it') await leave();
        lifecycle(tester, [AppLifecycleState.inactive, if (way == 'minimized') AppLifecycleState.hidden]);
        await tester.pump();
        await tester.pump(const Duration(seconds: 5));
        expect(fixture.session.captured, isFalse);
        expect(claims(fixture), before, reason: 'nothing is taken from the program in front');
        if (way == 'as Windows tells it') {
          viewFocus(tester, ViewFocusState.focused);
          await tester.pump(Duration.zero);
        }
        lifecycle(tester, [if (way == 'minimized') AppLifecycleState.inactive, AppLifecycleState.resumed]);
        await tester.pump();
        // Restored, the state goes through inactive: that release settles first.
        await tester.pump(Duration.zero);
        await tester.pump();
        expect(fixture.session.captured, isTrue);
        expect([claims(fixture), fixture.media.again, fixture.media.used], [before + 1, 1, 0]);
        fixture.socket.sent.clear();
        fixture.media.events.add({'type': 'input', 'event': 'key', 'vk': 0x41, 'scan': 30, 'down': true, 'extended': false});
        await tester.pump();
        expect(fixture.inputs.map((event) => event['vk']), [0x41]);
        // The first click tells Windows that the desktop is in use; it needs no claim of its own.
        for (var click = 0; click < 2; click++) {
          await fixture.mouse.down(fixture.point(tester, .4, .6));
          await tester.pump();
          await fixture.mouse.up();
          await tester.pump();
        }
        expect(fixture.inputs.where((event) => event['event'] == 'button').map((event) => event['down']), [true, false, true, false]);
        expect([claims(fixture), fixture.media.again, fixture.media.used], [before + 1, 1, 1]);
        // And again, each time.
        if (way == 'as Windows tells it') await leave();
        lifecycle(tester, [AppLifecycleState.inactive]);
        await tester.pump();
        await tester.pump(const Duration(seconds: 1));
        if (way == 'as Windows tells it') viewFocus(tester, ViewFocusState.focused);
        lifecycle(tester, [AppLifecycleState.resumed]);
        await tester.pump();
        await tester.pump();
        expect(fixture.session.captured, isTrue);
        expect(fixture.media.again, 2);
      } finally {
        tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
        await fixture.close(tester);
      }
    });
  }

  for (final how in ['the release key', 'a dialog']) {
    testWidgets('A keyboard the user took back with $how stays with this PC when the window comes back', (tester) async {
      final fixture = PointerFixture();
      try {
        await fixture.mount(tester, claim: false, childWindow: true);
        await tester.pump();
        expect(fixture.session.captured, isTrue);
        final context = tester.element(find.byType(RemoteView));
        if (how == 'the release key') {
          fixture.media.events.add({'type': 'capture.released'});
        } else {
          FocusManager.instance.primaryFocus?.unfocus();
          unawaited(showDialog<void>(context: context, builder: (_) => const AlertDialog(title: Text('Local settings'))));
        }
        await tester.pump();
        await tester.pump(const Duration(seconds: 1));
        expect(fixture.session.captured, isFalse);
        final before = claims(fixture);
        lifecycle(tester, [AppLifecycleState.inactive]);
        await tester.pump();
        lifecycle(tester, [AppLifecycleState.resumed]);
        await tester.pump();
        await tester.pump(const Duration(seconds: 1));
        expect(claims(fixture), before);
        if (how == 'a dialog') Navigator.of(context).pop();
        await tester.pumpAndSettle();
        expect(claims(fixture), before);
        await fixture.mouse.down(fixture.point(tester, .4, .6));
        await tester.pump();
        await fixture.mouse.up();
        await tester.pump();
        expect(fixture.session.captured, isTrue);
        expect([claims(fixture), fixture.media.again], [before + 1, 0]);
      } finally {
        tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
        await fixture.close(tester);
      }
    });
  }

  testWidgets('The window comes back a moment before Windows allows its keyboard', (tester) async {
    final fixture = PointerFixture();
    try {
      await fixture.mount(tester, claim: false, childWindow: true);
      await tester.pump();
      lifecycle(tester, [AppLifecycleState.inactive]);
      await tester.pump();
      await tester.pump(const Duration(seconds: 1));
      fixture.media.claimReplies.addAll([false, true]);
      lifecycle(tester, [AppLifecycleState.resumed]);
      await tester.pump();
      await tester.pump();
      expect(fixture.session.captured, isFalse);
      await tester.pump(const Duration(milliseconds: 150));
      await tester.pump();
      expect(fixture.session.captured, isTrue);
      expect(fixture.media.again, 2);
    } finally {
      tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
      await fixture.close(tester);
    }
  });

  // A wheel goes to what is under the pointer, as in Windows' own windows, whoever has the keyboard.
  Future<void> leaveFront(WidgetTester tester, PointerFixture fixture) async {
    fixture.media.leave();
    await tester.pump(Duration.zero);
    viewFocus(tester, ViewFocusState.unfocused);
    await tester.pump(Duration.zero);
    lifecycle(tester, [AppLifecycleState.inactive]);
    await tester.pump();
    await tester.pump(const Duration(seconds: 1));
    expect(fixture.session.captured, isFalse);
  }
  Future<void> turn(WidgetTester tester, Offset at, [Offset by = const Offset(0, 100)]) =>
      tester.sendEventToBinding(PointerScrollEvent(position: at, scrollDelta: by, kind: PointerDeviceKind.mouse));
  for (final left in ['for another program', 'with its input given back']) {
    testWidgets('The wheel over the picture of a window left $left scrolls the desktop there, and nothing else goes out', (tester) async {
      final fixture = PointerFixture(horizontalWheel: left == 'for another program');
      try {
        await fixture.mount(tester, claim: false, childWindow: true);
        await tester.pump();
        expect(fixture.session.captured, isTrue);
        if (left == 'for another program') {
          await leaveFront(tester, fixture);
        } else {
          fixture.media.events.add({'type': 'capture.released'});
          await tester.pump();
          await tester.pump(const Duration(seconds: 1));
          expect(fixture.session.captured, isFalse);
        }
        final asked = List.of(fixture.media.captures), focus = FocusManager.instance.primaryFocus;
        fixture.socket.sent.clear();
        final at = fixture.point(tester, .7, .4);
        await turn(tester, at);
        await turn(tester, at, const Offset(100, 0));
        final pad = await tester.createGesture(kind: PointerDeviceKind.trackpad);
        await pad.panZoomStart(at);
        await pad.panZoomUpdate(at, pan: const Offset(0, 48));
        await pad.panZoomEnd();
        await tester.pump();
        await tester.pump(const Duration(seconds: 1));
        final sent = fixture.socket.sent.where((event) => '${event['type']}'.startsWith('input')).toList();
        expect(sent.map((event) => (event['event'], event['delta'], event['horizontal'])), [
          ('wheel', -120, null),
          if (fixture.horizontalWheel) ('wheel', 120, true),
          ('wheel', 120, null),
        ]);
        final place = fixture.share(tester, .7, .4);
        for (final event in sent) {
          expect([event['x'], event['y']], [closeTo(place.x, 1e-9), closeTo(place.y, 1e-9)]);
        }
        expect(fixture.media.captures, asked, reason: 'nothing is claimed, and nothing let go');
        expect(fixture.session.captured, isFalse);
        expect(FocusManager.instance.primaryFocus, same(focus));
        // Who has the keyboard once the window is in front does not change either.
        final before = claims(fixture);
        if (left == 'for another program') {
          viewFocus(tester, ViewFocusState.focused);
        } else {
          lifecycle(tester, [AppLifecycleState.inactive]);
          await tester.pump();
        }
        lifecycle(tester, [AppLifecycleState.resumed]);
        await tester.pump();
        await tester.pump(const Duration(seconds: 1));
        expect([fixture.session.captured, claims(fixture) - before, fixture.media.again], left == 'for another program' ? [true, 1, 1] : [false, 0, 0]);
      } finally {
        tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
        await fixture.close(tester);
      }
    });
  }

  testWidgets('The wheel of a window that is not in front stays with what covers its picture, and waits for a size and a copy', (tester) async {
    final fixture = PointerFixture();
    try {
      await fixture.mount(tester, claim: false, childWindow: true);
      await tester.pump();
      await leaveFront(tester, fixture);
      fixture.socket.sent.clear();
      final at = fixture.point(tester, .7, .4);
      List<Object?> scrolled() {
        final events = fixture.inputs;
        expect(events.every((event) => event['event'] == 'wheel'), isTrue);
        fixture.socket.sent.clear();
        return [for (final event in events) event['delta']];
      }

      await turn(tester, tester.getCenter(find.byKey(const Key('expand-session-toolbar'))));
      expect(scrolled(), isEmpty, reason: 'the bar lies there');
      // A question comes up while two fingers rest on the touchpad.
      final pad = await tester.createGesture(kind: PointerDeviceKind.trackpad);
      await pad.panZoomStart(at);
      final context = tester.element(find.byType(RemoteView));
      unawaited(showDialog<void>(context: context, builder: (_) => const AlertDialog(title: Text('Local settings'))));
      await tester.pump();
      await tester.pump(const Duration(seconds: 1));
      await pad.panZoomUpdate(at, pan: const Offset(0, 48));
      await turn(tester, at);
      Navigator.of(context).pop();
      await tester.pump();
      await tester.pump(const Duration(seconds: 1));
      await pad.panZoomUpdate(at, pan: const Offset(0, 96));
      await pad.panZoomEnd();
      expect(scrolled(), isEmpty);
      await turn(tester, at);
      expect(scrolled(), [-120]);
      // Not a question but a card over a part of the picture.
      await pad.panZoomStart(at);
      await pad.panZoomUpdate(at, pan: const Offset(0, 48));
      expect(scrolled(), [120]);
      final card = OverlayEntry(builder: (_) => Positioned(left: at.dx - 50, top: at.dy - 50, width: 100, height: 100, child: const ColoredBox(color: Colors.black)));
      Overlay.of(context).insert(card);
      await tester.pump();
      await pad.panZoomUpdate(at, pan: const Offset(0, 96));
      await pad.panZoomEnd();
      await turn(tester, at);
      expect(scrolled(), isEmpty);
      await turn(tester, at + const Offset(80, 0));
      expect(scrolled(), [-120], reason: 'beside the card');
      card.remove();
      await tester.pump();
      fixture.session.setClipboardTransferBlocked(true);
      await turn(tester, at);
      expect(scrolled(), isEmpty);
      fixture.session.setClipboardTransferBlocked(false);
      // The window has another size, and the desktop takes it a moment later.
      tester.view.physicalSize = const Size(1300, 720);
      await tester.pump();
      await turn(tester, at);
      expect(scrolled(), isEmpty);
      await tester.pump(const Duration(milliseconds: 250));
      await tester.pump();
      final request = fixture.socket.sent.singleWhere((event) => event['type'] == 'stream.resize');
      final ack = {...request, 'type': 'stream.resizing', 'resizeId': 'wheel-over', 'epoch': 1, 'timeoutMs': 90000};
      fixture.socket.incoming.add(jsonEncode(ack));
      await tester.pump();
      expect(fixture.session.resizing, isTrue);
      await turn(tester, at);
      expect(scrolled(), isEmpty);
      fixture.socket.incoming.add(jsonEncode({...startInfo, ...ack, 'type': 'stream.info', 'codec': 'h264', 'sessionId': fixture.session.connection.sessionId, 'sourceWidth': 1300, 'sourceHeight': 720, 'fpsTarget': 60}));
      await tester.pump();
      await tester.pump();
      fixture.socket.incoming.add(packet()..[2] = 1);
      await tester.pump();
      await tester.pump(const Duration(milliseconds: 60));
      await tester.pump(const Duration(milliseconds: 300));
      expect(fixture.session.resizing, isFalse);
      await turn(tester, at);
      expect(scrolled(), [-120]);
      expect(fixture.session.captured, isFalse);
    } finally {
      tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
      await fixture.close(tester);
    }
  });

  testWidgets('Before the first picture the wheel of a window that is not in front goes nowhere', (tester) async {
    final fixture = PointerFixture();
    try {
      lifecycle(tester, [AppLifecycleState.inactive]);
      await fixture.mount(tester, claim: false, childWindow: true, firstFrame: false);
      const at = Offset(800, 300);
      await turn(tester, at);
      expect(fixture.inputs, isEmpty);
      fixture.socket.incoming.add(packet());
      await tester.pump();
      await tester.pump(const Duration(seconds: 1));
      await turn(tester, at);
      expect(fixture.inputs.map((event) => event['event']), ['wheel']);
      expect(claims(fixture), 0);
    } finally {
      tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
      await fixture.close(tester);
    }
  });

  testWidgets('A click into the picture that brings its window back takes the keyboard as any click does', (tester) async {
    final fixture = PointerFixture();
    try {
      await fixture.mount(tester, claim: false, childWindow: true);
      await tester.pump();
      lifecycle(tester, [AppLifecycleState.inactive]);
      await tester.pump();
      await tester.pump(const Duration(seconds: 1));
      final before = claims(fixture);
      fixture.socket.sent.clear();
      lifecycle(tester, [AppLifecycleState.resumed]);
      await fixture.mouse.down(fixture.point(tester, .4, .6));
      await tester.pump();
      await fixture.mouse.up();
      await tester.pump();
      await tester.pump(const Duration(seconds: 1));
      expect(fixture.session.captured, isTrue);
      expect([claims(fixture), fixture.media.again], [before + 1, 0]);
      expect(fixture.inputs.where((event) => event['event'] == 'button').map((event) => event['down']), [true, false]);
    } finally {
      tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
      await fixture.close(tester);
    }
  });

  // desktop-switch-v1: Ctrl+Alt+Shift+Tab, or another window's bar, led here.
  Future<void> switchedTo(WidgetTester tester) => TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger.handlePlatformMessage(
    'multitap/window/events', const StandardMethodCodec().encodeSuccessEnvelope({'type': 'switchedTo'}), (_) {});
  for (final order in ['window active first', 'told first']) {
    testWidgets('A window the shortcut led to takes the keyboard again: $order', (tester) async {
      final fixture = PointerFixture();
      try {
        await fixture.mount(tester, claim: false, childWindow: true);
        await tester.pump();
        expect(fixture.session.captured, isTrue);
        // The user took the keyboard back before the window was left.
        fixture.media.events.add({'type': 'capture.released'});
        await tester.pump();
        tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
        await tester.pump();
        await tester.pump(const Duration(seconds: 1));
        expect(fixture.session.captured, isFalse);
        final claims = fixture.media.captures.where((enabled) => enabled).length;
        if (order == 'told first') {
          await switchedTo(tester);
          await tester.pump();
          expect(fixture.media.captures.where((enabled) => enabled), hasLength(claims), reason: 'not before the window is active');
          tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
        } else {
          tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
          await tester.pump();
          expect(fixture.session.captured, isFalse, reason: 'it was outside as the window was left');
          await switchedTo(tester);
        }
        await tester.pump();
        await tester.pump();
        expect(fixture.session.captured, isTrue);
        expect(fixture.media.captures.where((enabled) => enabled), hasLength(claims + 1));
        expect(fixture.media.again, 0, reason: 'asked for by name: every key is the desktop\'s');
        // Told again while it has the keyboard: nothing to do.
        await switchedTo(tester);
        await tester.pump();
        await tester.pump(const Duration(seconds: 1));
        expect(fixture.media.captures.where((enabled) => enabled), hasLength(claims + 1));
      } finally {
        tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
        await fixture.close(tester);
      }
    });
  }

  // Windows tells of the view's focus, the app that the user was led here, and
  // in a later turn the app's state. A minimized window's state comes back
  // through inactive, which releases once more.
  for (final order in ['as Windows tells it', 'focus told too', 'window active first', 'told between', 'told first']) {
    for (final left in ['with the keyboard', 'without it']) {
      testWidgets('A minimized window the user was led to has the keyboard once its release has settled: $order, left $left', (tester) async {
        final fixture = PointerFixture();
        try {
          if (order == 'as Windows tells it') {
            // There Flutter's focus itself ends and comes back with the app's state.
            debugDefaultTargetPlatformOverride = TargetPlatform.windows;
            FocusManager.instance.listenToApplicationLifecycleChangesIfSupported();
          }
          await fixture.mount(tester, claim: false, childWindow: true);
          await tester.pump();
          expect(fixture.session.captured, isTrue);
          if (left == 'with the keyboard') {
            fixture.media.leave();
          } else {
            fixture.media.events.add({'type': 'capture.released'});
          }
          await tester.pump(Duration.zero);
          if (order == 'as Windows tells it' || order == 'focus told too') {
            viewFocus(tester, ViewFocusState.unfocused);
            await tester.pump(Duration.zero);
          }
          lifecycle(tester, [AppLifecycleState.inactive, AppLifecycleState.hidden]);
          await tester.pump();
          await tester.pump(const Duration(seconds: 2));
          expect(fixture.session.captured, isFalse);
          final before = claims(fixture);
          final reply = fixture.media.releaseReply = Completer<void>();
          if (order == 'as Windows tells it' || order == 'focus told too') {
            viewFocus(tester, ViewFocusState.focused);
            await switchedTo(tester);
            await tester.pump(Duration.zero);
          }
          if (order == 'told first') await switchedTo(tester);
          lifecycle(tester, [AppLifecycleState.inactive]);
          if (order == 'told between') await switchedTo(tester);
          lifecycle(tester, [AppLifecycleState.resumed]);
          if (order == 'window active first') await switchedTo(tester);
          await tester.pump();
          await tester.pump();
          expect(claims(fixture), before, reason: 'the release is still under way');
          reply.complete();
          fixture.media.releaseReply = null;
          // No time passes: nothing waits for the next change of the session.
          for (var turn = 0; turn < 4; turn++) {
            await tester.pump(Duration.zero);
          }
          expect(fixture.session.captured, isTrue);
          expect([claims(fixture), fixture.media.again], [before + 1, 0], reason: 'asked for by name: every key is the desktop\'s');
          await tester.pump(const Duration(seconds: 1));
          expect(fixture.session.captured, isTrue);
          expect(claims(fixture), before + 1);
        } finally {
          debugDefaultTargetPlatformOverride = null;
          tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
          await fixture.close(tester);
        }
      });
    }
  }

  testWidgets('The shortcut does not take the keyboard from an open question', (tester) async {
    final fixture = PointerFixture();
    try {
      await fixture.mount(tester, claim: false, childWindow: true);
      await tester.pump();
      final context = tester.element(find.byType(RemoteView));
      unawaited(showDialog<void>(context: context, builder: (_) => const AlertDialog(title: Text('Local settings'), content: TextField(autofocus: true))));
      await tester.pump();
      await tester.pump(const Duration(seconds: 1));
      final claims = fixture.media.captures.where((enabled) => enabled).length;
      await switchedTo(tester);
      await tester.pump();
      await tester.pump(const Duration(seconds: 1));
      expect(fixture.media.captures.where((enabled) => enabled), hasLength(claims));
      expect(tester.widget<EditableText>(find.byType(EditableText)).focusNode.hasFocus, isTrue);
    } finally {
      await fixture.close(tester);
    }
  });

  testWidgets('A first quick Down and Up waits for native ownership and reaches the VM in order', (tester) async {
    final fixture = PointerFixture();
    final pending = Completer<bool>();
    try {
      await fixture.mount(tester, claim: false);
      fixture.media.repeatedClaim = pending;
      final at = fixture.point(tester, .4, .6);
      await fixture.mouse.down(at);
      await tester.pump();
      await fixture.mouse.up();
      await tester.pump();
      expect(fixture.inputs.where((event) => event['event'] == 'button'), isEmpty);
      pending.complete(true);
      await tester.pump();
      await tester.pump();
      expect(fixture.inputs.where((event) => event['event'] == 'button').map((event) => event['down']), [true, false]);
      expect(fixture.session.captured, isTrue);
    } finally {
      if (!pending.isCompleted) pending.complete(false);
      fixture.media.repeatedClaim = null;
      await fixture.close(tester);
    }
  });

  testWidgets('Picture focus return routes native keys and a later capture release blocks them', (tester) async {
    final fixture = PointerFixture();
    try {
      await fixture.mount(tester);
      FocusManager.instance.primaryFocus?.unfocus();
      await tester.pump(Duration.zero);
      expect(fixture.session.captured, isFalse);
      await fixture.mouse.down(fixture.point(tester, .4, .6));
      await tester.pump(Duration.zero);
      await fixture.mouse.up();
      await tester.pump(Duration.zero);
      expect(fixture.session.captured, isTrue);
      fixture.socket.sent.clear();
      fixture.media.events.add({'type': 'input', 'event': 'key', 'vk': 0x42, 'scan': 48, 'down': true, 'extended': false});
      fixture.media.events.add({'type': 'input', 'event': 'key', 'vk': 0x42, 'scan': 48, 'down': false, 'extended': false});
      await tester.pump();
      expect(fixture.inputs.where((event) => event['event'] == 'key').map((event) => event['down']), [true, false]);
      fixture.media.events.add({'type': 'capture.released'});
      await tester.pump();
      fixture.socket.sent.clear();
      fixture.media.events.add({'type': 'input', 'event': 'key', 'vk': 0x43, 'scan': 46, 'down': true, 'extended': false});
      await tester.pump();
      expect(fixture.inputs.where((event) => event['event'] == 'key'), isEmpty);
    } finally {
      await fixture.close(tester);
    }
  });

  testWidgets('A new picture claim waits for its held native release and its reset events before claiming again', (tester) async {
    final fixture = PointerFixture();
    final release = Completer<void>();
    try {
      await fixture.mount(tester);
      expect(fixture.media.nativeHeld, isTrue);
      fixture.media.releaseReply = release;
      FocusManager.instance.primaryFocus?.unfocus();
      await tester.pump();
      expect(fixture.media.nativeHeld, isFalse);
      expect(fixture.session.captured, isFalse);
      fixture.socket.sent.clear();
      final claims = fixture.media.captures.where((enabled) => enabled).length;
      await fixture.mouse.down(fixture.point(tester, .4, .6));
      await tester.pump();
      await fixture.mouse.up();
      await tester.pump();
      expect(fixture.media.captures.where((enabled) => enabled), hasLength(claims));
      expect(fixture.inputs.where((event) => event['event'] == 'button'), isEmpty);
      release.complete();
      // A null pump duration flushes microtasks but does not elapse FakeAsync
      // timers. Explicit zero runs the production event-loop release barrier.
      await tester.pump(Duration.zero);
      await tester.pump(Duration.zero);
      expect(fixture.media.captures.where((enabled) => enabled), hasLength(claims + 1));
      expect(fixture.session.captured, isTrue);
      expect(fixture.media.nativeHeld, isTrue);
      expect(fixture.inputs.where((event) => event['event'] == 'button').map((event) => event['down']), [true, false]);
      fixture.media.events.add({'type': 'input', 'event': 'key', 'vk': 0x44, 'scan': 32, 'down': true, 'extended': false});
      await tester.pump();
      expect(fixture.inputs.where((event) => event['event'] == 'key').map((event) => event['vk']), [0x44]);
    } finally {
      if (!release.isCompleted) release.complete();
      fixture.media.releaseReply = null;
      await fixture.close(tester);
    }
  });

  testWidgets('Old native reset arriving after a new tap discards that uncertain tap but recovers keyboard after the release reply', (tester) async {
    final fixture = PointerFixture();
    final release = Completer<void>();
    try {
      await fixture.mount(tester);
      fixture.media.releaseReply = release;
      fixture.media.deferReleaseEvents = true;
      FocusManager.instance.primaryFocus?.unfocus();
      await tester.pump();
      final claims = fixture.media.captures.where((enabled) => enabled).length;
      fixture.socket.sent.clear();
      await fixture.mouse.down(fixture.point(tester, .4, .6));
      await tester.pump();
      await fixture.mouse.up();
      await tester.pump();
      expect(fixture.media.captures.where((enabled) => enabled), hasLength(claims));
      release.complete();
      await tester.pump(Duration.zero);
      await tester.pump(Duration.zero);
      expect(fixture.session.captured, isTrue);
      expect(fixture.media.nativeHeld, isTrue);
      expect(fixture.inputs.where((event) => event['event'] == 'button'), isEmpty,
          reason: 'An old ownership reset invalidates uncertain pointer coordinates; it must never produce an orphan Up.');
      fixture.media.events.add({'type': 'input', 'event': 'key', 'vk': 0x45, 'scan': 18, 'down': true, 'extended': false});
      await tester.pump();
      expect(fixture.inputs.where((event) => event['event'] == 'key').map((event) => event['vk']), [0x45]);
    } finally {
      if (!release.isCompleted) release.complete();
      fixture.media.releaseReply = null;
      await fixture.close(tester);
    }
  });

  for (final loss in ['background', 'local-dialog']) {
    testWidgets('A genuine $loss while the old native release waits prevents a new claim', (tester) async {
      final fixture = PointerFixture();
      final release = Completer<void>();
      try {
        await fixture.mount(tester);
        fixture.media.releaseReply = release;
        FocusManager.instance.primaryFocus?.unfocus();
        await tester.pump();
        final claims = fixture.media.captures.where((enabled) => enabled).length;
        await fixture.mouse.down(fixture.point(tester, .4, .6));
        await tester.pump();
        await fixture.mouse.up();
        if (loss == 'background') {
          tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
        } else {
          final context = tester.element(find.byType(RemoteView));
          unawaited(showDialog<void>(context: context, builder: (_) => const AlertDialog(title: Text('Local settings'), content: TextField(autofocus: true))));
        }
        await tester.pump();
        release.complete();
        await tester.pump();
        await tester.pump();
        expect(fixture.media.captures.where((enabled) => enabled), hasLength(claims));
        expect(fixture.session.captured, isFalse);
        expect(fixture.media.nativeHeld, isFalse);
        expect(fixture.inputs.where((event) => event['event'] == 'button'), isEmpty);
        if (loss == 'background') tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
      } finally {
        if (!release.isCompleted) release.complete();
        fixture.media.releaseReply = null;
        await fixture.close(tester);
      }
    });
  }

  testWidgets('A local dialog during viewport resize stays authoritative after it closes and the new frame arrives', (tester) async {
    final fixture = PointerFixture();
    try {
      await fixture.mount(tester);
      tester.view.physicalSize = const Size(1300, 720);
      await tester.pump();
      await tester.pump(const Duration(milliseconds: 250));
      await tester.pump();
      final request = fixture.socket.sent.singleWhere((event) => event['type'] == 'stream.resize');
      final ack = {...request, 'type': 'stream.resizing', 'resizeId': 'input-focus', 'epoch': 1, 'timeoutMs': 90000};
      fixture.socket.incoming.add(jsonEncode(ack));
      await tester.pump();
      expect(fixture.session.resizing, isTrue);
      final context = tester.element(find.byType(RemoteView));
      unawaited(showDialog<void>(context: context, builder: (_) => const AlertDialog(title: Text('Local settings'), content: TextField(autofocus: true))));
      await tester.pump();
      await tester.pump();
      Navigator.of(tester.element(find.byType(AlertDialog))).pop();
      await tester.pump();
      await tester.pump(const Duration(milliseconds: 250));
      fixture.socket.incoming.add(jsonEncode({...startInfo, ...ack, 'type': 'stream.info', 'codec': 'h264', 'sessionId': fixture.session.connection.sessionId, 'sourceWidth': 1300, 'sourceHeight': 720, 'fpsTarget': 60}));
      await tester.pump();
      await tester.pump();
      fixture.socket.incoming.add(packet()..[2] = 1);
      await tester.pump();
      await tester.pump(const Duration(milliseconds: 60));
      expect(fixture.session.resizing, isFalse);
      expect(fixture.session.captured, isFalse);
      expect(fixture.media.nativeHeld, isFalse);
    } finally {
      await fixture.close(tester);
    }
  });

  for (final loss in ['focus', 'lifecycle', 'native-reset', 'menu']) {
    testWidgets('A pending first click cannot replay after $loss', (tester) async {
      final fixture = PointerFixture();
      final pending = Completer<bool>();
      try {
        await fixture.mount(tester, claim: false);
        fixture.media.repeatedClaim = pending;
        await fixture.mouse.down(fixture.point(tester, .4, .6));
        await tester.pump();
        await fixture.mouse.up();
        switch (loss) {
          case 'focus':
            FocusManager.instance.primaryFocus?.unfocus();
          case 'lifecycle':
            tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
          case 'native-reset':
            fixture.media.events.add({'type': 'input.reset'});
          case 'menu':
            final context = tester.element(find.byType(RemoteView));
            unawaited(showDialog<void>(context: context, builder: (_) => const AlertDialog(title: Text('Local menu'))));
        }
        await tester.pump();
        pending.complete(true);
        await tester.pump();
        await tester.pump();
        expect(fixture.inputs.where((event) => event['event'] == 'button'), isEmpty);
        if (loss == 'lifecycle') tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
      } finally {
        if (!pending.isCompleted) pending.complete(false);
        fixture.media.repeatedClaim = null;
        await fixture.close(tester);
      }
    });
  }

  testWidgets('A focused captured picture sends a quick Down and Up without awaiting another native claim', (tester) async {
    final fixture = PointerFixture();
    await fixture.mount(tester);
    final pending = Completer<bool>();
    fixture.media.repeatedClaim = pending;
    try {
      final calls = fixture.media.captures.length;
      final listener = tester.widgetList<Listener>(
        find.descendant(of: find.byType(RemoteView), matching: find.byType(Listener)),
      ).singleWhere((value) => value.onPointerDown != null &&
          value.onPointerUp != null && value.onPointerMove != null &&
          value.onPointerHover != null && value.onPointerSignal != null);
      final at = fixture.point(tester, .4, .6);
      // One platform packet can contain both transitions. No pump/microtask
      // between these production Listener callbacks may lose the Down.
      listener.onPointerDown!(PointerDownEvent(
        position: at,
        kind: PointerDeviceKind.mouse,
        buttons: kPrimaryMouseButton,
      ));
      listener.onPointerUp!(PointerUpEvent(position: at, kind: PointerDeviceKind.mouse));
      expect(
        fixture.inputs.where((event) => event['event'] == 'button').map((event) => event['down']),
        [true, false],
        reason: 'Existing capture must preserve the click before a repeated native RPC can complete.',
      );
      expect(fixture.media.captures.length, calls, reason: 'Already-owned input needs no new native claim.');
      expect(pending.isCompleted, isFalse);
      expect(fixture.session.captured, isTrue);
    } finally {
      if (!pending.isCompleted) pending.complete(true);
      fixture.media.repeatedClaim = null;
      await fixture.close(tester);
    }
  });

  tearDown(() {
    final binding = TestWidgetsFlutterBinding.instance;
    final messenger = binding.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(
      const MethodChannel('multitap/window'),
      null,
    );
    messenger.setMockMethodCallHandler(
      const MethodChannel('multitap/window/events'),
      null,
    );
  });

  testWidgets(
    'Hover and drag deliver their final position after motion stops',
    (tester) async {
      final fixture = PointerFixture();
      await fixture.mount(tester);
      try {
        await fixture.queue(tester);
        expect(fixture.inputs, isEmpty);
        await fixture.advance(tester, 16);
        expect(
          fixture.inputs.single['x'],
          closeTo(fixture.share(tester, .7, .6).x, 1e-9),
        );
        await fixture.mouse.down(fixture.point(tester, .7, .6));
        await tester.pump();
        await fixture.mouse.moveTo(fixture.point(tester, .8, .6));
        await fixture.mouse.moveTo(fixture.point(tester, .9, .6));
        await fixture.advance(tester, 16);
        expect(
          fixture.inputs.last['x'],
          closeTo(fixture.share(tester, .9, .6).x, 1e-9),
        );
        expect(fixture.inputs.last['event'], 'move');
        await fixture.mouse.up();
        await tester.pump();
        expect(
          fixture.inputs
              .where((e) => e['event'] == 'button')
              .map((e) => e['down']),
          [true, false],
        );
        expect(fixture.inputs.last['event'], 'button');
        expect(
          fixture.inputs.last['x'],
          closeTo(fixture.share(tester, .9, .6).x, 1e-9),
        );
      } finally {
        await fixture.close(tester);
      }
    },
  );

  group('A drag across the session toolbar (2026-10-26)', () {
    const handle = Key('expand-session-toolbar');
    const bar = Key('session-command-bar');
    IgnorePointer gate(WidgetTester tester) => tester.widget<IgnorePointer>(
      find.byKey(const Key('session-toolbar-pointer')),
    );
    List<Map<String, dynamic>> buttons(PointerFixture fixture) =>
        fixture.inputs.where((e) => e['event'] == 'button').toList();
    double y(WidgetTester tester, PointerFixture fixture, Offset at) {
      final rect = fixture.bounds(tester);
      return ((at.dy - rect.top).round() / (rect.height - 1)).clamp(0.0, 1.0);
    }

    testWidgets(
      'keeps moving the remote over the handle and releases there once',
      (tester) async {
        final fixture = PointerFixture();
        await fixture.mount(tester);
        try {
          // A mouse stands on whole pixels.
          final centre = tester.getCenter(find.byKey(handle));
          final over = Offset(
            centre.dx.floorToDouble(),
            centre.dy.floorToDouble(),
          );
          await fixture.mouse.down(fixture.point(tester, .5, .5));
          await tester.pump();
          await tester.pump();
          expect(gate(tester).ignoring, isTrue);
          for (final target in [
            Offset(over.dx, 300),
            over,
            over + const Offset(18, 0),
          ]) {
            await fixture.mouse.moveTo(target);
            await fixture.advance(tester, 16);
          }
          final moves = fixture.inputs.where((e) => e['event'] == 'move');
          expect(moves.length, greaterThanOrEqualTo(3));
          expect(moves.last['y'], closeTo(y(tester, fixture, over), 1e-6));
          await fixture.mouse.up();
          await tester.pump();
          await tester.pump();
          expect(buttons(fixture).map((e) => e['down']), [true, false]);
          expect(
            buttons(fixture).last['y'],
            closeTo(y(tester, fixture, over), 1e-6),
          );
          // Nothing released the remote: the drag was never cut.
          expect(
            fixture.socket.sent.where((e) => e['type'] == 'input.reset'),
            isEmpty,
          );
          expect(fixture.session.captured, isTrue);
          // The handle did not react and takes the pointer again.
          expect(find.byKey(bar), findsNothing);
          expect(gate(tester).ignoring, isFalse);
        } finally {
          await fixture.close(tester);
        }
      },
    );

    testWidgets(
      'releasing over a command of a pinned bar never runs it and sends one up first',
      (tester) async {
        final fixture = PointerFixture();
        await fixture.mount(tester);
        try {
          await tester.tap(find.byKey(handle));
          await tester.pump(Duration.zero);
          // 바 열어 두기 is a switch of the bar's 설정 panel: it
          // applies in place and the panel stays, so it is closed here. No
          // time passes, so the panel goes at once. Its row hands its key to
          // its InkWell too: the first match is the row.
          await tester.tap(find.byKey(const Key('remote-settings')));
          await tester.pump(Duration.zero);
          await tester.pump(Duration.zero);
          await tester.tap(find.byKey(const Key('pin-session-toolbar')).first);
          await tester.pump(Duration.zero);
          Navigator.of(
            tester.element(find.byKey(const Key('session-settings-panel'))),
          ).pop();
          await tester.pump(Duration.zero);
          await tester.pump(Duration.zero);
          expect(find.byKey(const Key('session-settings-panel')), findsNothing);
          // A click into the picture: pinned, the bar stays.
          await fixture.mouse.moveTo(fixture.point(tester, .5, .6));
          await fixture.mouse.down(fixture.point(tester, .5, .6));
          await tester.pump(Duration.zero);
          await tester.pump(Duration.zero);
          expect(find.byKey(bar), findsOneWidget);
          expect(fixture.session.captured, isTrue);
          final target = tester.getCenter(
            find.byKey(const Key('stream-menu-화면')),
          );
          final mark = fixture.socket.sent.length;
          await fixture.mouse.moveTo(target);
          await fixture.advance(tester, 16);
          await fixture.mouse.up();
          await tester.pump();
          await tester.pump();
          final after = fixture.socket.sent.skip(mark).toList();
          final up = after.indexWhere(
            (e) => e['event'] == 'button' && e['down'] == false,
          );
          final reset = after.indexWhere((e) => e['type'] == 'input.reset');
          expect(up, greaterThanOrEqualTo(0));
          expect(
            after.where((e) => e['event'] == 'button'),
            hasLength(1),
            reason: 'One release, no extra press from the toolbar.',
          );
          // Once the button is up, resting on the bar may hand input back,
          // but only after the remote got its release.
          expect(reset < 0 || reset > up, isTrue);
          expect(find.byKey(bar), findsOneWidget);
          // The release over the 화면 button did not open its panel.
          await tester.pumpAndSettle();
          expect(find.byKey(const Key('session-screen-panel')), findsNothing);
          expect(find.byKey(const Key('stream-windowed')), findsNothing);
        } finally {
          await fixture.close(tester);
        }
      },
    );

    testWidgets('a release outside the window still reaches the remote', (
      tester,
    ) async {
      final fixture = PointerFixture();
      await fixture.mount(tester);
      try {
        await fixture.mouse.down(fixture.point(tester, .5, .5));
        await tester.pump();
        await tester.pump();
        await fixture.mouse.moveTo(const Offset(640, -40));
        await fixture.advance(tester, 16);
        await fixture.mouse.up();
        await tester.pump();
        expect(buttons(fixture).map((e) => e['down']), [true, false]);
        expect(buttons(fixture).last['y'], 0);
        expect(gate(tester).ignoring, isFalse);
      } finally {
        await fixture.close(tester);
      }
    });

    testWidgets('a cancelled press resets remote input and frees the toolbar', (
      tester,
    ) async {
      final fixture = PointerFixture();
      await fixture.mount(tester);
      try {
        await fixture.mouse.down(fixture.point(tester, .5, .5));
        await tester.pump();
        await tester.pump();
        expect(gate(tester).ignoring, isTrue);
        await fixture.mouse.cancel();
        await tester.pump();
        expect(
          fixture.socket.sent.where((e) => e['type'] == 'input.reset'),
          isNotEmpty,
          reason: 'Nothing may stay pressed on the remote.',
        );
        expect(gate(tester).ignoring, isFalse);
      } finally {
        await fixture.close(tester);
      }
    });
  });

  testWidgets(
    'Pending movement precedes each native key without merging keys',
    (tester) async {
      final fixture = PointerFixture();
      await fixture.mount(tester);
      try {
        await fixture.queue(tester);
        fixture.media.events.add({
          'type': 'input',
          'event': 'key',
          'vk': 65,
          'scan': 30,
          'down': true,
        });
        fixture.media.events.add({
          'type': 'input',
          'event': 'key',
          'vk': 65,
          'scan': 30,
          'down': false,
        });
        await tester.pump();
        expect(fixture.inputs.map((e) => e['event']), ['move', 'key', 'key']);
        expect(
          fixture.inputs.first['x'],
          closeTo(fixture.share(tester, .7, .6).x, 1e-9),
        );
        expect(fixture.inputs.skip(1).map((e) => e['down']), [true, false]);
        await fixture.advance(tester, 32);
        expect(fixture.inputs, hasLength(3));
      } finally {
        await fixture.close(tester);
      }
    },
  );

  testWidgets(
    'Button and wheel boundaries replace pending movement before dispatch',
    (tester) async {
      final fixture = PointerFixture();
      await fixture.mount(tester);
      try {
        await fixture.queue(tester);
        await fixture.mouse.down(fixture.point(tester, .8, .6));
        await tester.pump();
        expect(fixture.inputs.map((e) => e['event']), ['move', 'button']);
        expect(
          fixture.inputs.first['x'],
          closeTo(fixture.share(tester, .8, .6).x, 1e-9),
        );
        await fixture.mouse.up();
        await tester.pump();
        fixture.socket.sent.clear();
        await fixture.queue(tester);
        await tester.sendEventToBinding(
          PointerScrollEvent(
            position: fixture.point(tester, .9, .6),
            scrollDelta: const Offset(0, 20),
            kind: PointerDeviceKind.mouse,
          ),
        );
        expect(fixture.inputs.map((e) => e['event']), ['move', 'wheel']);
        expect(
          fixture.inputs.first['x'],
          closeTo(fixture.share(tester, .9, .6).x, 1e-9),
        );
        await fixture.advance(tester, 32);
        expect(fixture.inputs, hasLength(2));
      } finally {
        await fixture.close(tester);
      }
    },
  );

  for (final loss in ['focus', 'native-reset', 'capture', 'lifecycle']) {
    testWidgets('$loss cancels queued movement before capture is reacquired', (
      tester,
    ) async {
      final fixture = PointerFixture();
      await fixture.mount(tester);
      try {
        await fixture.queue(tester);
        switch (loss) {
          case 'focus':
            FocusManager.instance.primaryFocus?.unfocus();
          case 'native-reset':
            fixture.media.events.add({'type': 'input.reset'});
          case 'capture':
            fixture.media.events.add({'type': 'capture.released'});
          case 'lifecycle':
            tester.binding.handleAppLifecycleStateChanged(
              AppLifecycleState.inactive,
            );
        }
        await tester.pump(Duration.zero);
        expect(fixture.inputs, isEmpty);
        if (loss == 'lifecycle') {
          tester.binding.handleAppLifecycleStateChanged(
            AppLifecycleState.resumed,
          );
        }
        await fixture.mouse.down(fixture.point(tester, .4, .6));
        await tester.pump(Duration.zero);
        await tester.pump(Duration.zero);
        await fixture.mouse.up();
        await tester.pump(Duration.zero);
        fixture.socket.sent.clear();
        await fixture.advance(tester, 32);
        expect(fixture.inputs, isEmpty);
      } finally {
        await fixture.close(tester);
      }
    });
  }

  testWidgets(
    'Epoch replacement discards moves even when texture ID is reused',
    (tester) async {
      final fixture = PointerFixture();
      await fixture.mount(tester);
      try {
        await fixture.queue(tester);
        final change = fixture.session.resizeViewport(1300, 720);
        await tester.pump();
        final request = fixture.socket.sent.singleWhere(
          (e) => e['type'] == 'stream.resize',
        );
        final ack = {
          ...request,
          'type': 'stream.resizing',
          'resizeId': 'pointer-epoch',
          'epoch': 1,
          'timeoutMs': 90000,
        };
        fixture.socket.incoming.add(jsonEncode(ack));
        await tester.pump();
        await tester.pump();
        fixture.socket.incoming.add(
          jsonEncode({
            ...startInfo,
            ...ack,
            'type': 'stream.info',
            'codec': 'h264',
            'sessionId': fixture.session.connection.sessionId,
            'sourceWidth': 1300,
            'sourceHeight': 720,
            'fpsTarget': 60,
          }),
        );
        await tester.pump();
        await tester.pump();
        expect(fixture.session.resizing, isTrue);
        expect(fixture.session.textureId, 42);
        final frame = packet()..[2] = 1;
        fixture.socket.incoming.add(frame);
        await tester.pump();
        await tester.pump(const Duration(milliseconds: 60));
        expect(await change, isTrue);
        await fixture.session.capture(true);
        await tester.pump();
        fixture.socket.sent.clear();
        await fixture.advance(tester, 32);
        expect(fixture.inputs, isEmpty);
      } finally {
        await fixture.close(tester);
      }
    },
  );

  testWidgets(
    'Disposal and a new session cannot receive the old pending timer',
    (tester) async {
      final old = PointerFixture();
      await old.mount(tester);
      await old.queue(tester);
      await old.mouse.removePointer();
      final fresh = PointerFixture();
      await fresh.mount(tester, key: 'replacement-view');
      try {
        old.socket.sent.clear();
        fresh.socket.sent.clear();
        await fresh.advance(tester, 32);
        expect(old.inputs, isEmpty);
        expect(fresh.inputs, isEmpty);
      } finally {
        await fresh.close(tester);
        unawaited(old.media.events.close());
      }
    },
  );

  testWidgets('An old ordering revoker cannot unbind the current view', (
    tester,
  ) async {
    final fixture = PointerFixture();
    await fixture.mount(tester);
    try {
      var oldFlushes = 0, oldDiscards = 0, newFlushes = 0, newDiscards = 0;
      final old = fixture.session.bindPointerOrdering(
        beforeKey: () => oldFlushes++,
        discard: () => oldDiscards++,
      );
      final current = fixture.session.bindPointerOrdering(
        beforeKey: () => newFlushes++,
        discard: () => newDiscards++,
      );
      expect(oldDiscards, 1);
      old();
      fixture.media.events.add({'type': 'input', 'event': 'key', 'down': true});
      await tester.pump();
      expect(oldFlushes, 0);
      expect(newFlushes, 1);
      fixture.media.events.add({'type': 'input.reset'});
      await tester.pump();
      expect(newDiscards, 1);
      current();
      fixture.media.events.add({
        'type': 'input',
        'event': 'key',
        'down': false,
      });
      await tester.pump();
      expect(newFlushes, 1);
      expect(newDiscards, 2);
    } finally {
      await fixture.close(tester);
    }
  });
}
