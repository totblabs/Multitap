// A connection that ends, is resumed or waits while something else holds the
// view: a file paste, a minimized window, a size change. The actual RemoteView and session; sockets, media, clipboard and
// window are fakes.
import 'dart:async';
import 'dart:convert';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/clipboard_session.dart';
import 'package:multitap_client/data/remote_session.dart';
import 'package:multitap_client/models/desktop_machine.dart';
import 'package:multitap_client/models/session_cleanup.dart';
import 'package:multitap_client/models/session_display_mode.dart';
import 'package:multitap_client/models/stream_options.dart';
import 'package:multitap_client/ui/remote_view.dart';

import 'display_change_robustness_test.dart' show ViewFixture, mockWindow;
import 'display_remote_test.dart' show machine;
import 'remote_session_test.dart' show SessionSocket, packet;
import 'viewport_session_test.dart'
    show DeferredCaptureMedia, ResizeMedia, startInfo;

/// A file paste that runs until the channel has closed, [closing] after the
/// session asked it to.
class _Paste extends ClipboardSession {
  _Paste(this.closing)
    : super(
        url: Uri.parse('wss://fixture.invalid/clipboard'),
        token: 'fixture-only',
        sessionId: 'fixture-only',
      );
  final Duration closing;
  bool running = true, ended = false;
  @override
  bool get closed => ended;
  @override
  bool get transferring => running;
  @override
  bool get userWaiting => running;
  @override
  ClipboardProgress? get progress => running
      ? const ClipboardProgress(
          sending: false,
          format: 'tree',
          fileCount: 2,
          folderCount: 0,
          fileIndex: 1,
          transferred: 1,
          total: 2,
          fileName: 'a.bin',
        )
      : null;
  @override
  Future<void> close({String reason = 'clipboard_closed'}) async {
    await Future<void>.delayed(closing);
    running = false;
    ended = true;
    notifyListeners();
  }
}

Future<void> _size(WidgetTester t) async {
  t.view.devicePixelRatio = 1;
  t.view.physicalSize = const Size(800, 600);
  addTearDown(t.view.reset);
  await mockWindow(t);
}

Future<void> _minimize(WidgetTester t) async {
  t.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
  t.binding.handleAppLifecycleStateChanged(AppLifecycleState.hidden);
  await t.pump();
  await t.pump(const Duration(seconds: 1));
}

void _restore(WidgetTester t) {
  t.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
  t.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
}

Future<void> _finish(WidgetTester t, List<ViewFixture> fixtures) async {
  if (t.binding.lifecycleState == AppLifecycleState.hidden) _restore(t);
  await t.pumpWidget(const SizedBox.shrink());
  for (final fixture in fixtures) {
    unawaited(fixture.session.close());
  }
  await t.pump(const Duration(seconds: 8));
  for (final fixture in fixtures) {
    unawaited(fixture.media.events.close());
  }
}

ViewFixture _fixture(List<ViewFixture> fixtures) {
  final socket = SessionSocket(), media = ResizeMedia();
  final fixture = ViewFixture(
    socket,
    media,
    ViewFixture.build(socket, media),
  );
  fixtures.add(fixture);
  return fixture;
}

void main() {
  // The second one outlasts the 2 s the session gives its clipboard: nothing
  // but the transfer's own end tells the view then.
  for (final closing in const [
    Duration(milliseconds: 200),
    Duration(milliseconds: 4000),
  ]) {
    for (final minimized in [false, true]) {
      testWidgets(
        'A connection lost during a file paste is made again once the paste '
        'has ended (${closing.inMilliseconds} ms'
        '${minimized ? ', minimized' : ''})',
        (t) async {
          await _size(t);
          final fixtures = <ViewFixture>[];
          final first = _fixture(fixtures);
          var reconnects = 0;
          await t.pumpWidget(
            MaterialApp(
              home: RemoteView(
                machine: machine(1),
                initialOptions: const StreamOptions(),
                initialDisplayMode: SessionDisplayMode.windowed,
                load: () async => first.session,
                onRefreshDesktop: () async => machine(1),
                onReconnect: (_) async {
                  reconnects++;
                  return _fixture(fixtures).session;
                },
              ),
            ),
          );
          await t.pump();
          await t.pump();
          try {
            await first.initialFrame(t);
            first.session.clipboard = _Paste(closing);
            // Any session change: the view looks at the clipboard.
            first.session.setClipboardTransferBlocked(false);
            first.socket.incoming.add(packet());
            for (var n = 0; n < 15; n++) {
              await t.pump(const Duration(milliseconds: 100));
            }
            expect(
              first.session.clipboardTransferBlocked,
              isFalse,
              reason: 'the desktop stays usable while files are copied',
            );
            if (minimized) await _minimize(t);
            unawaited(first.session.networkLost());
            await t.pump();
            await t.pump(const Duration(milliseconds: 20));
            expect(first.session.canAutomaticallyReconnect, isTrue);
            expect(reconnects, 0, reason: 'the paste still runs');
            for (var n = 0; n < 80 && reconnects == 0; n++) {
              await t.pump(const Duration(milliseconds: 100));
            }
            expect(reconnects, 1);
            expect(t.takeException(), isNull);
          } finally {
            await _finish(t, fixtures);
          }
        },
      );
    }
  }

  testWidgets(
    'A window minimized while it waits for the desktop connects once the desktop is ready',
    (t) async {
      await _size(t);
      final fixtures = <ViewFixture>[];
      var ready = false, connects = 0;
      final cleaning = DesktopMachine(
        id: 'qa-vm',
        name: 'QA VM',
        description: '',
        kind: MachineKind.vm,
        status: MachineStatus.awaitingHost,
        specification: 'Windows',
        accent: Colors.blue,
        hostOnline: true,
        interactiveSession: true,
        sessionCleanup: const SessionCleanupState(
          pending: true,
        ),
      );
      await t.pumpWidget(
        MaterialApp(
          home: RemoteView(
            machine: cleaning,
            initialOptions: const StreamOptions(),
            initialDisplayMode: SessionDisplayMode.windowed,
            load: () async {
              connects++;
              return _fixture(fixtures).session;
            },
            onRefreshDesktop: () async => ready ? machine(1) : cleaning,
          ),
        ),
      );
      try {
        await t.pump();
        await t.pump(const Duration(seconds: 1));
        expect(connects, 0);
        await _minimize(t);
        ready = true;
        for (var n = 0; n < 60 && connects == 0; n++) {
          await t.pump(const Duration(milliseconds: 100));
        }
        expect(connects, 1, reason: 'still minimized');
        expect(t.takeException(), isNull);
      } finally {
        await _finish(t, fixtures);
      }
    },
  );

  // session-resume-v1: the connection goes away while the size change waits
  // for the input to be let go of.
  testWidgets(
    'A size change that meets a lost connection is not recorded, and the resumed session goes on',
    (t) async {
      final socket = SessionSocket(), media = DeferredCaptureMedia();
      final session = RemoteSession(
        connection: BrokerConnection(
          sessionId: 'resize-session',
          webSocketUrl: Uri.parse('wss://fixture.invalid/resize-session'),
          options: const StreamOptions(),
          epochMedia: true,
          viewportProvisioning: true,
          sessionResume: true,
          resumeGraceMs: 15000,
        ),
        token: 'fixture-only',
        media: media,
        dialer: (_, _) async => socket,
      );
      Map<String, dynamic> about(String type) => {
        'type': type,
        'sessionId': 'resize-session',
      };
      Future<void> settle() async {
        for (var n = 0; n < 20; n++) {
          await t.pump(const Duration(milliseconds: 1));
        }
      }

      unawaited(session.start());
      await settle();
      socket.incoming.add(jsonEncode(startInfo));
      await settle();
      socket.incoming.add(packet());
      await settle();
      expect(session.frameReady, isTrue, reason: session.error);
      await session.capture(true);
      media.release = Completer<void>();
      bool? applied;
      unawaited(session.resizeViewport(1600, 900).then((v) => applied = v));
      await settle();
      expect(applied, isNull);
      // The Host left: the server drops what is sent to it until it is back.
      socket.incoming.add(jsonEncode(about('session.resuming')));
      await settle();
      expect(session.resuming, isTrue);
      media.release!.complete();
      await settle();
      expect(session.resizing, isFalse);
      expect(applied, isFalse);
      expect(socket.sent.where((e) => e['type'] == 'stream.resize'), isEmpty);
      socket.incoming.add(jsonEncode(about('session.resumed')));
      await settle();
      expect(session.resuming, isFalse);
      // 15 s later an unanswered change would end the session.
      for (var n = 0; n < 17; n++) {
        socket.incoming.add(packet());
        await t.pump(const Duration(seconds: 1));
      }
      expect(session.closed, isFalse, reason: session.diagnosticCode);
      unawaited(session.close());
      await t.pump(const Duration(seconds: 3));
      await media.events.close();
    },
  );

  testWidgets(
    'The keyboard stays with the desktop when a size change met a lost connection',
    (t) async {
      await _size(t);
      _restore(t);
      const sessionId = 'display-change-fixture';
      final socket = SessionSocket(), media = DeferredCaptureMedia();
      final session = RemoteSession(
        connection: BrokerConnection(
          sessionId: sessionId,
          webSocketUrl: Uri.parse('wss://fixture.invalid/$sessionId'),
          epochMedia: true,
          viewportProvisioning: true,
          sessionResume: true,
          resumeGraceMs: 15000,
          options: const StreamOptions(),
        ),
        token: 'fixture-only',
        media: media,
        dialer: (_, _) async => socket,
      );
      final fixture = ViewFixture(socket, media, session);
      String event(String type) =>
          jsonEncode({'type': type, 'sessionId': sessionId});
      await t.pumpWidget(
        MaterialApp(
          home: RemoteView(
            machine: machine(1),
            initialOptions: const StreamOptions(),
            initialDisplayMode: SessionDisplayMode.windowed,
            load: () async => session,
          ),
        ),
      );
      await t.pump();
      await t.pump();
      try {
        await fixture.initialFrame(t);
        await fixture.waitFor(t, 1);
        await fixture.apply(
          t,
          await fixture.acknowledge(t, fixture.requests.single),
        );
        await t.tapAt(const Offset(400, 300));
        for (var n = 0; n < 10 && !session.captured; n++) {
          await t.pump(const Duration(milliseconds: 100));
        }
        expect(session.captured, isTrue, reason: 'the desktop has the keyboard');
        media.release = Completer<void>();
        t.view.physicalSize = const Size(1600, 900);
        await t.pump();
        await t.pump(const Duration(milliseconds: 1000));
        await t.pump();
        socket.incoming.add(event('session.resuming'));
        await t.pump();
        expect(session.resuming, isTrue);
        media.release!.complete();
        media.release = null;
        await t.pump();
        await t.pump(const Duration(seconds: 1));
        expect(fixture.requests, hasLength(1), reason: 'nothing while away');
        expect(session.captured, isTrue);
        socket.incoming.add(event('session.resumed'));
        await t.pump();
        await fixture.waitFor(t, 2);
        await fixture.apply(
          t,
          await fixture.acknowledge(t, fixture.requests.last),
        );
        for (var n = 0; n < 10 && !session.captured; n++) {
          await t.pump(const Duration(milliseconds: 100));
        }
        expect(session.captured, isTrue);
        expect(session.closed, isFalse, reason: session.diagnosticCode);
        expect(t.takeException(), isNull);
      } finally {
        await _finish(t, [fixture]);
      }
    },
  );
}
