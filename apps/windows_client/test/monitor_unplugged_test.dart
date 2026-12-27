// A monitor that goes away while the remote window spans both (모든 모니터
// 사용): what is shown stays inside the window that is left, and its button
// goes on in full screen there. The actual RemoteView with an in-memory relay
// and media; the native window and the monitors are fixtures.
import 'dart:convert';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/clipboard_session.dart';
import 'package:multitap_client/data/remote_session.dart';
import 'package:multitap_client/data/session_windows.dart';
import 'package:multitap_client/data/track_stream.dart';
import 'package:multitap_client/l10n/l10n.dart';
import 'package:multitap_client/models/session_display_mode.dart';
import 'package:multitap_client/models/stream_options.dart';
import 'package:multitap_client/ui/remote_view.dart';
import 'package:multitap_client/ui/session_status_panel.dart';

import 'remote_session_test.dart' show SessionSocket;
import 'stream_display_entry_test.dart' show entryMachine;
import 'track_stream_test.dart' as fixture;

const _full = Key('continue-in-full-screen');

/// The primary on the right: its part of the spanning window starts where the
/// window that is left ends.
const _primary = Rect.fromLTWH(0, 0, 1280, 720);
const _other = Rect.fromLTWH(-1280, 0, 1280, 720);

final _plan = TrackPlan(const [
  TrackViewport('0', 1280, 720, 0, 0),
  TrackViewport('1', 1280, 720, -1280, 0),
]);

Map<String, Object?> _layout() {
  final bounds = _primary.expandToInclude(_other);
  Map<String, Object?> monitor(String id, Rect rect) => {
    'id': id,
    'x': rect.left.toInt(),
    'y': rect.top.toInt(),
    'width': rect.width.toInt(),
    'height': rect.height.toInt(),
    'primary': id == '0',
    'dpi': 96,
  };
  return {
    'x': bounds.left.toInt(),
    'y': bounds.top.toInt(),
    'width': bounds.width.toInt(),
    'height': bounds.height.toInt(),
    'monitors': [monitor('0', _primary), monitor('1', _other)],
  };
}

/// A file copy that runs and blocks nothing else.
class _Copy extends ClipboardSession {
  _Copy()
    : super(
        url: Uri.parse('wss://fixture.invalid/api/v1/sessions/qa/clipboard'),
        token: 'fixture-only',
        sessionId: 'track-session',
      );
  @override
  bool get busy => true;
  @override
  bool get userWaiting => true;
  @override
  ClipboardProgress? get progress => const ClipboardProgress(
    sending: true,
    format: 'files',
    fileCount: 2,
    fileIndex: 1,
    transferred: 1048576,
    total: 4194304,
  );
}

/// This PC's window and its monitors, and what the view asked of both.
class _Pc {
  _Pc(this.t, {this.both = true}) {
    t.view.devicePixelRatio = 1;
    t.view.physicalSize = both ? const Size(2560, 720) : _primary.size;
    addTearDown(t.view.resetDevicePixelRatio);
    addTearDown(t.view.resetPhysicalSize);
    final messenger = t.binding.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(_events, (_) async => null);
    messenger.setMockMethodCallHandler(_window, (call) async {
      if (call.method == 'monitorLayout') {
        // As the runner answers for any count but two.
        if (!both) {
          throw PlatformException(code: 'local_display_layout_unavailable');
        }
        return _layout();
      }
      calls.add('${call.method}:${call.arguments}');
      return call.method == 'allMonitors' || call.method == 'fullscreen'
          ? call.arguments
          : null;
    });
    addTearDown(() {
      messenger.setMockMethodCallHandler(_window, null);
      messenger.setMockMethodCallHandler(_events, null);
    });
  }
  static const _window = MethodChannel('multitap/window');
  static const _events = MethodChannel('multitap/window/events');
  final WidgetTester t;
  final calls = <String>[];
  bool both;

  /// Windows takes a monitor away or gives it back: the runner lays the
  /// window over what there is and reports the change.
  Future<void> monitors({required bool both}) async {
    this.both = both;
    t.view.physicalSize = both ? const Size(2560, 720) : _primary.size;
    await t.binding.defaultBinaryMessenger.handlePlatformMessage(
      'multitap/window/events',
      const StandardMethodCodec().encodeSuccessEnvelope({
        'type': 'displayLayoutChanged',
      }),
      (_) {},
    );
    await t.pump();
    // The view asks for the new layout 650 ms after the last change.
    await t.pump(const Duration(milliseconds: 700));
    await t.pump();
  }
}

Map<String, dynamic> _info() => {
  ...fixture.info(),
  'tracks': [
    for (final track in _plan.outputs)
      {
        'id': track.id,
        'epoch': 1,
        'width': track.width,
        'height': track.height,
        'sourceWidth': track.width,
        'sourceHeight': track.height,
        'left': track.x + 1280,
        'top': track.y,
        'primary': track.id == '0',
        'bitrateTarget': 6000000,
      },
  ],
};

Map<String, dynamic> _stats() => {
  ...fixture.trackStats(),
  'tracks': [
    for (final track in _plan.outputs)
      {
        'id': track.id,
        'epoch': 1,
        'width': track.width,
        'height': track.height,
        'textureId': track.id == '0' ? 90 : 91,
        'decodedFrames': 1,
      },
  ],
};

/// A window over both monitors with both pictures up. [body] gets what the
/// next connections asked for: `tracks` or `single:<monitor>`.
Future<void> _spanning(
  WidgetTester t,
  Future<void> Function(
    _Pc pc,
    RemoteSession session,
    List<String> connects,
    List<SessionDisplayMode> modes,
  )
  body,
) async {
  final pc = _Pc(t), media = fixture.TrackMedia(), socket = SessionSocket();
  final connects = <String>[], modes = <SessionDisplayMode>[];
  final session = RemoteSession(
    connection: BrokerConnection.fromJson(
      {...fixture.response(), 'tracks': _plan.toJson()},
      Uri.parse('https://cloud.example.com'),
      requestedOptions: fixture.options,
      requestedTracks: _plan,
    ),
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
          prepareDisplaysOnEntry: true,
          load: () async => fail('A connection over both monitors is tracks.'),
          onConfigureDisplays: (count) async => entryMachine(count),
          onConnectTracks: (_, _) async {
            connects.add('tracks');
            return session;
          },
          onReconnect: (StreamOptions options) async {
            connects.add('single:${options.monitor}');
            throw const BrokerException('network_error');
          },
          onDisplayMode: modes.add,
          windowActions: SessionWindowActions(closeWindow: () async {}),
        ),
      ),
    );
    for (var i = 0; i < 6; i++) {
      await t.pump();
    }
    socket.incoming.add(jsonEncode(_info()));
    await t.pump();
    await t.pump();
    socket.incoming.add(fixture.packet(0));
    socket.incoming.add(fixture.packet(1));
    media.currentStats = _stats();
    await t.pump(const Duration(seconds: 1));
    await t.pump();
    await t.pump();
    expect(session.frameReady, isTrue, reason: session.error);
    expect(find.byKey(const Key('local-output-0')), findsOneWidget);
    expect(find.byKey(const Key('local-output-1')), findsOneWidget);
    expect(connects, ['tracks']);
    connects.clear();
    pc.calls.clear();
    await body(pc, session, connects, modes);
  } finally {
    await t.pumpWidget(const SizedBox.shrink());
    final closing = session.close();
    await t.pump(const Duration(seconds: 3));
    await t.pump();
    await closing;
    await media.events.close();
  }
}

/// The whole of [finder] lies in the window as it is now.
void _visible(WidgetTester t, Finder finder, String what) {
  final window = Offset.zero & t.view.physicalSize, at = t.getRect(finder);
  expect(
    window.contains(at.topLeft) && window.contains(at.bottomRight),
    isTrue,
    reason: '$what $at must lie inside the window that is left, $window',
  );
}

void main() {
  testWidgets(
    'With a monitor gone the card and the bar are in the window that is left, and the card goes on in full screen there',
    (t) async {
      await _spanning(t, (pc, session, connects, modes) async {
        final handle = find.byKey(const Key('session-tab'));
        // Over both monitors the bar is on the primary one, the right half.
        expect(t.getRect(handle).left, greaterThan(1280));
        await pc.monitors(both: false);
        expect(find.byKey(const Key('local-output-0')), findsNothing);
        expect(find.text('화면을 표시할 수 없어요'), findsOneWidget);
        _visible(t, find.byKey(const Key('leave-remote-connection')), 'card');
        _visible(t, handle, 'bar');
        expect(session.closed, isFalse, reason: session.error);
        expect(
          find.text('모니터 구성이 바뀌었어요.\n원래대로 되돌리거나 전체 화면으로 계속하세요.'),
          findsOneWidget,
        );
        _visible(t, find.byKey(_full), 'button');
        expect(find.text('전체 화면으로 계속'), findsOneWidget);

        await t.tap(find.byKey(_full));
        for (var i = 0; i < 12; i++) {
          await t.pump();
        }
        expect(pc.calls, contains('fullscreen:true'));
        expect(pc.calls.where((call) => call.startsWith('all')), isEmpty);
        expect(connects, ['single:0'], reason: 'one output, asked for once');
        expect(modes.last, SessionDisplayMode.fullscreen);
        expect(session.closed, isTrue);
        expect(t.takeException(), isNull);
      });
    },
  );

  testWidgets(
    'Both pictures come back by themselves once the same monitors are there again',
    (t) async {
      await _spanning(t, (pc, session, connects, _) async {
        await pc.monitors(both: false);
        expect(find.byKey(_full), findsOneWidget);
        await pc.monitors(both: true);
        expect(find.byKey(_full), findsNothing);
        expect(find.byKey(const Key('local-output-0')), findsOneWidget);
        expect(find.byKey(const Key('local-output-1')), findsOneWidget);
        expect(
          t.getRect(find.byKey(const Key('session-tab'))).left,
          greaterThan(1280),
        );
        expect(session.closed, isFalse, reason: session.error);
        expect(connects, isEmpty);
      });
    },
  );

  testWidgets(
    'While files are copied the button ends nothing and says why',
    (t) async {
      await _spanning(t, (pc, session, connects, modes) async {
        session.clipboard = _Copy();
        // ignore: invalid_use_of_protected_member, invalid_use_of_visible_for_testing_member
        session.notifyListeners();
        await t.pump(const Duration(milliseconds: 800));
        await pc.monitors(both: false);
        await t.tap(find.byKey(_full));
        await t.pump();
        final said = find.text('파일 복사 중이에요. 끝난 뒤 다시 시도하세요.');
        expect(said, findsOneWidget);
        _visible(t, said, 'notice');
        for (var i = 0; i < 12; i++) {
          await t.pump();
        }
        expect(session.closed, isFalse, reason: session.error);
        expect(connects, isEmpty);
        expect(modes, isEmpty);
        expect(pc.calls.where((call) => call.startsWith('full')), isEmpty);
        await t.pump(const Duration(seconds: 2));
      });
    },
  );

  for (final (language, label) in const [
    ('ko', '전체 화면으로 계속'),
    ('en', 'Continue in full screen'),
  ]) {
    testWidgets(
      'A connection over both monitors that finds one goes on in full screen at the button ($language)',
      (t) async {
        // Back to Korean in the next test's setUp (flutter_test_config).
        AppLanguageController.debugSystemLanguage = language;
        AppLanguageController.instance.debugReset();
        final pc = _Pc(t, both: false);
        final connects = <String>[], modes = <SessionDisplayMode>[];
        await t.pumpWidget(
          MaterialApp(
            home: RemoteView(
              machine: entryMachine(2),
              initialDisplayMode: SessionDisplayMode.allMonitors,
              prepareDisplaysOnEntry: true,
              load: () async => fail('Entry must use prepared options.'),
              onConfigureDisplays: (count) async {
                connects.add('count:$count');
                return entryMachine(count);
              },
              onConnectTracks: (_, _) async => fail('One monitor is there.'),
              onReconnect: (StreamOptions options) async {
                connects.add('single:${options.monitor}');
                throw const BrokerException('network_error');
              },
              onDisplayMode: modes.add,
              windowActions: SessionWindowActions(closeWindow: () async {}),
            ),
          ),
        );
        for (var i = 0; i < 12; i++) {
          await t.pump();
        }
        expect(connects, isEmpty);
        expect(pc.calls, isEmpty, reason: 'the window was not spread');
        // The same monitors can be tried again as well.
        final retry = find.byKey(const Key('retry-remote-connection'));
        expect(retry, findsOneWidget);
        expect(t.widget(retry), isA<OutlinedButton>());
        expect(t.widget(find.byKey(_full)), isA<FilledButton>());
        expect(find.text(label), findsOneWidget);

        await t.tap(find.byKey(_full));
        for (var i = 0; i < 12; i++) {
          await t.pump();
        }
        expect(pc.calls, contains('fullscreen:true'));
        // Maximize means full screen from now on, as in a window that
        // connected at once.
        expect(pc.calls, contains('maximizeToFullscreen:true'));
        expect(connects, ['count:1', 'single:0']);
        expect(modes, [SessionDisplayMode.fullscreen]);
        // That connection's own failure offers the ordinary card again.
        expect(find.byKey(_full), findsNothing);
        expect(find.byType(SessionStatusPanel), findsOneWidget);
        expect(t.takeException(), isNull);
        await t.pumpWidget(const SizedBox.shrink());
        await t.pump();
      },
    );
  }
}
