// Minimize and restore of a remote window: minimizing must not end the
// connection or need a restart of the client. The actual RemoteView with an
// in-memory relay and media; no native window, monitor or decoder is used.
import 'dart:convert';

import 'package:flutter/gestures.dart';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/remote_session.dart';
import 'package:multitap_client/data/session_windows.dart';
import 'package:multitap_client/data/track_stream.dart';
import 'package:multitap_client/models/session_display_mode.dart';
import 'package:multitap_client/ui/remote_view.dart';

import 'profile_track_resize_test.dart' as resize_fixture;
import 'remote_session_test.dart' show SessionSocket, packet;
import 'stream_display_entry_test.dart' show entryMachine;
import 'track_stream_test.dart' as track_fixture;
import 'viewport_session_test.dart' as viewport_fixture;

const _changedLayout = '모니터 구성이 바뀌었어요.\n원래대로 되돌리거나 전체 화면으로 계속하세요.';

/// The two local monitors the fixture's outputs pair with ([second]: the
/// other monitor's size, beside the first).
Map<String, Object?> _monitors({(int, int) second = (1280, 720)}) => {
  'x': 0,
  'y': 0,
  'width': 640 + second.$1,
  'height': second.$2 > 360 ? second.$2 : 360,
  'monitors': [
    {
      'id': '0',
      'x': 0,
      'y': 0,
      'width': 640,
      'height': 360,
      'primary': true,
      'dpi': 96,
    },
    {
      'id': '1',
      'x': 640,
      'y': 0,
      'width': second.$1,
      'height': second.$2,
      'primary': false,
      'dpi': 144,
    },
  ],
};

/// The Host's per-output rates, as the relay passes them about once a second;
/// each one is a session change the view hears.
String _hostStats() => jsonEncode({
  'type': 'stream.tracks.stats',
  'sessionId': 'track-session',
  'topologyEpoch': 1,
  'measuredMs': 1000,
  'tracks': [
    for (final id in ['0', '1'])
      {
        'id': id,
        'epoch': 1,
        'capturedFps': 60.0,
        'encodedFps': 60.0,
        'bitrateKbps': 4000.0,
      },
  ],
});

Future<void> _connected(
  WidgetTester t,
  Future<void> Function(RemoteSession session, SessionSocket socket) body, {
  BrokerConnection? connection,
  Map<String, Object?> Function() monitors = _monitors,
  Map<String, dynamic> Function() info = track_fixture.info,
  track_fixture.TrackMedia? media,
  ValueChanged<SessionDisplayMode>? onDisplayMode,
  SessionWindowActions? windowActions,
}) async {
  media ??= track_fixture.TrackMedia();
  t.view.devicePixelRatio = 1;
  t.view.physicalSize = const Size(1920, 720);
  addTearDown(t.view.resetDevicePixelRatio);
  addTearDown(t.view.resetPhysicalSize);
  final messenger =
      TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
  const window = MethodChannel('multitap/window');
  const events = MethodChannel('multitap/window/events');
  messenger.setMockMethodCallHandler(events, (_) async => null);
  messenger.setMockMethodCallHandler(window, (call) async {
    if (call.method == 'monitorLayout') return monitors();
    if (call.method == 'primaryRegion') return null;
    return call.method == 'allMonitors' || call.method == 'fullscreen';
  });
  addTearDown(() {
    messenger.setMockMethodCallHandler(window, null);
    messenger.setMockMethodCallHandler(events, null);
  });
  final socket = SessionSocket();
  final session = RemoteSession(
    connection: connection ?? track_fixture.connection(),
    token: 'fixture-only-token',
    media: media,
    dialer: (_, _) async => socket,
  );
  try {
    await t.pumpWidget(
      MaterialApp(
        home: RemoteView(
          machine: entryMachine(2),
          initialDisplayMode: SessionDisplayMode.allMonitors,
          load: () async => session,
          onConnectTracks: (_, _) async => session,
          onDisplayMode: onDisplayMode,
          windowActions: windowActions,
        ),
      ),
    );
    for (var i = 0; i < 6; i++) {
      await t.pump();
    }
    socket.incoming.add(jsonEncode(info()));
    await t.pump();
    await t.pump();
    socket.incoming.add(track_fixture.packet(0));
    socket.incoming.add(track_fixture.packet(1));
    media.currentStats = track_fixture.trackStats();
    await t.pump(const Duration(seconds: 1));
    await t.pump();
    await t.pump();
    expect(session.frameReady, isTrue, reason: session.error);
    expect(find.byKey(const Key('local-output-0')), findsOneWidget);
    expect(find.byKey(const Key('local-output-1')), findsOneWidget);
    await body(session, socket);
    expect(session.closed, isFalse, reason: session.error);
  } finally {
    t.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
    await t.pumpWidget(const SizedBox.shrink());
    final closing = session.close();
    await t.pump(const Duration(seconds: 3));
    await t.pump();
    await closing;
    await media.events.close();
  }
}

/// [span] of steady session traffic, a change about every 300 ms.
Future<void> _traffic(
  WidgetTester t,
  SessionSocket socket,
  Duration span,
) async {
  for (var waited = Duration.zero; waited < span;) {
    socket.incoming.add(_hostStats());
    await t.pump(const Duration(milliseconds: 300));
    waited += const Duration(milliseconds: 300);
  }
}

void main() {
  testWidgets(
    'A minimized single-output window keeps its picture, size and input after restore',
    (t) async {
      t.view.devicePixelRatio = 1;
      t.view.physicalSize = const Size(1280, 720);
      addTearDown(t.view.resetDevicePixelRatio);
      addTearDown(t.view.resetPhysicalSize);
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
      final socket = SessionSocket(), media = viewport_fixture.ResizeMedia();
      final session = RemoteSession(
        connection: viewport_fixture.connection,
        token: 'fixture-only-token',
        media: media,
        dialer: (_, _) async => socket,
      );
      try {
        await t.pumpWidget(
          MaterialApp(
            home: RemoteView(
              machine: entryMachine(1),
              load: () async => session,
            ),
          ),
        );
        await t.pump();
        await t.pump();
        socket.incoming.add(jsonEncode(viewport_fixture.startInfo));
        await t.pump();
        await t.pump();
        socket.incoming.add(packet());
        await t.pump();
        await t.pump();
        expect(session.frameReady, isTrue, reason: session.error);
        expect(find.byType(Texture), findsOneWidget);
        socket.sent.clear();
        t.view.physicalSize = Size.zero;
        t.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
        t.binding.handleAppLifecycleStateChanged(AppLifecycleState.hidden);
        for (var n = 0; n < 7; n++) {
          socket.incoming.add(packet());
          await t.pump(const Duration(milliseconds: 300));
        }
        t.view.physicalSize = const Size(1280, 720);
        t.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
        t.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
        await t.pump();
        expect(find.byType(Texture), findsOneWidget);
        for (var n = 0; n < 7; n++) {
          socket.incoming.add(packet());
          await t.pump(const Duration(milliseconds: 300));
        }
        expect(session.closed, isFalse, reason: session.error);
        expect(find.byType(Texture), findsOneWidget);
        expect(
          socket.sent.where((e) => e['type'] == 'stream.resize'),
          isEmpty,
          reason: 'an empty minimized view never resizes the remote screen',
        );
        final picture = t.getRect(find.byKey(const Key('remote-image-bounds')));
        final mouse = await t.createGesture(kind: PointerDeviceKind.mouse);
        await mouse.addPointer(location: picture.center);
        await mouse.down(picture.center);
        await t.pump();
        await t.pump();
        expect(session.captured, isTrue);
        await mouse.up();
        await t.pump();
        await mouse.removePointer();
      } finally {
        t.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
        await t.pumpWidget(const SizedBox.shrink());
        final closing = session.close();
        await t.pump(const Duration(seconds: 3));
        await t.pump();
        await closing;
        await media.events.close();
      }
    },
  );

  testWidgets(
    'A minimized 모든 모니터 window shows both outputs again at once after restore',
    (t) async {
      await _connected(t, (session, socket) async {
        // Windows minimize: the view becomes empty, then the app is hidden.
        t.view.physicalSize = Size.zero;
        t.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
        t.binding.handleAppLifecycleStateChanged(AppLifecycleState.hidden);
        await _traffic(t, socket, const Duration(seconds: 2));
        // Restore: the same window size and scale come back.
        t.view.physicalSize = const Size(1920, 720);
        t.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
        t.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
        await t.pump();
        expect(
          find.text(_changedLayout),
          findsNothing,
          reason: 'restoring the same window is not a monitor change',
        );
        expect(find.byKey(const Key('local-output-0')), findsOneWidget);
        expect(find.byKey(const Key('local-output-1')), findsOneWidget);
        await _traffic(t, socket, const Duration(seconds: 2));
        expect(find.text(_changedLayout), findsNothing);
        // Input comes back with a click into the picture, like after Alt+Tab.
        socket.sent.clear();
        final surface = find.byKey(const Key('local-output-1'));
        final mouse = await t.createGesture(kind: PointerDeviceKind.mouse);
        await mouse.addPointer(location: t.getCenter(surface));
        await mouse.down(t.getCenter(surface));
        await t.pump();
        await t.pump();
        expect(session.captured, isTrue);
        expect(
          socket.sent.where(
            (e) =>
                e['type'] == 'input' &&
                e['event'] == 'button' &&
                e['down'] == true &&
                e['track'] == '1',
          ),
          hasLength(1),
        );
        await mouse.up();
        await t.pump();
        await mouse.removePointer();
      });
    },
  );

  testWidgets(
    'The release key over both monitors gives back the keyboard alone, and the window has it again once it comes back',
    (t) async {
      final media = track_fixture.TrackMedia();
      final modes = <SessionDisplayMode>[];
      await _connected(
        t,
        (session, socket) async {
          expect(session.captured, isTrue);
          // The keyboard hook let go, and the runner left the window alone.
          media.events.add({'type': 'input.reset'});
          media.events.add({'type': 'capture.released'});
          await t.pump();
          await TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
              .handlePlatformMessage(
                'multitap/window/events',
                const StandardMethodCodec().encodeSuccessEnvelope({
                  'type': 'keyboardReleased',
                }),
                (_) {},
              );
          await _traffic(t, socket, const Duration(seconds: 1));
          expect(
            session.captured,
            isFalse,
            reason: 'still in front: the keyboard is this PC\'s until it goes',
          );
          expect(find.byKey(const Key('local-output-0')), findsOneWidget);
          expect(find.byKey(const Key('local-output-1')), findsOneWidget);
          t.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
          await _traffic(t, socket, const Duration(milliseconds: 600));
          expect(session.captured, isFalse);
          t.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
          await _traffic(t, socket, const Duration(milliseconds: 600));
          expect(session.captured, isTrue);
          expect(modes, isEmpty, reason: 'the display mode did not change');
        },
        media: media,
        onDisplayMode: modes.add,
        // A window of its own takes the keyboard as it opens.
        windowActions: SessionWindowActions(closeWindow: () async {}),
      );
    },
  );

  testWidgets(
    'Over a 모든 모니터 window that is not in front the wheel scrolls the output under the pointer',
    (t) async {
      await _connected(t, (session, socket) async {
        t.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
        await t.pump();
        expect(session.captured, isFalse);
        socket.sent.clear();
        for (final at in const [
          Offset(160, 90),
          Offset(1280, 180),
          // Below the smaller monitor: no output there.
          Offset(160, 600),
        ]) {
          await t.sendEventToBinding(
            PointerScrollEvent(
              position: at,
              scrollDelta: const Offset(0, 100),
              kind: PointerDeviceKind.mouse,
            ),
          );
        }
        await t.pump(const Duration(milliseconds: 100));
        Map<String, Object> wheel(String track, double x, double y) => {
          'type': 'input',
          'event': 'wheel',
          'delta': -120,
          'x': x,
          'y': y,
          'topologyEpoch': 1,
          'track': track,
          'epoch': 1,
        };
        expect(
          socket.sent.where((e) => '${e['type']}'.startsWith('input')).toList(),
          // Outputs of 640x360 and 1280x720 side by side, each from its first pixel (0) to its last (1).
          [wheel('0', 160 / 639, 90 / 359), wheel('1', 640 / 1279, 180 / 719)],
        );
        expect(session.captured, isFalse);
      });
    },
  );

  testWidgets(
    'A monitor change made while the Host is away is applied once it is back',
    (t) async {
      var second = (1280, 720);
      await _connected(
        t,
        (session, socket) async {
          String event(String type) =>
              jsonEncode({'type': type, 'sessionId': 'track-session'});
          List<Map<String, dynamic>> changes() => socket.sent
              .where((e) => e['type'] == 'stream.tracks.resize')
              .toList();
          socket.incoming.add(event('session.resuming'));
          await t.pump();
          expect(session.resuming, isTrue);
          // The other monitor takes another resolution meanwhile.
          second = (1600, 900);
          t.view.physicalSize = const Size(2240, 900);
          await t.pump();
          for (var n = 0; n < 7; n++) {
            await t.pump(const Duration(milliseconds: 300));
          }
          expect(changes(), isEmpty, reason: 'nothing reaches the Host now');
          expect(session.resizing, isFalse);
          // Back: the layout is read again and the change goes out.
          socket.incoming.add(event('session.resumed'));
          await t.pump();
          expect(session.resuming, isFalse);
          await _traffic(t, socket, const Duration(milliseconds: 1500));
          expect(changes(), hasLength(1));
        },
        // Outputs that can change in place (group-v1), and session-resume-v1.
        connection: BrokerConnection.fromJson(
          {
            ...track_fixture.response(),
            'streamProfileTracksProtocol': profileTracksProtocol,
            'sessionResumeProtocol': 'session-resume-v1',
            'resumeGraceMs': 15000,
          },
          Uri.parse('https://cloud.example.com'),
          requestedOptions: track_fixture.options,
          requestedTracks: track_fixture.plan(),
          requestedProfileTracks: true,
          requestedSessionResume: true,
        ),
        info: () => resize_fixture.metadata(track_fixture.plan()),
        monitors: () => _monitors(second: second),
      );
    },
  );

  testWidgets(
    'Steady session traffic cannot postpone the re-read of a changed layout',
    (t) async {
      await _connected(t, (session, socket) async {
        // A real change (another scale on the same pixels) needs the re-read.
        t.view.devicePixelRatio = 1.5;
        await t.pump();
        expect(find.text(_changedLayout), findsOneWidget);
        // Stats, pongs and Host rates arrive about three times a second; each
        // used to restart the 650 ms wait, so the read never came.
        await _traffic(t, socket, const Duration(milliseconds: 1200));
        expect(find.text(_changedLayout), findsNothing);
        expect(find.byKey(const Key('local-output-0')), findsOneWidget);
        expect(find.byKey(const Key('local-output-1')), findsOneWidget);
      });
    },
  );
}
