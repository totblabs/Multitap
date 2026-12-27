// session-resume-v1 (session_resume.dart, Broker session-resume.mjs): a lost
// socket is replaced with the broker's single-use token and the stream goes
// on; anything the broker ended on purpose ends as before. Sockets, media and
// clocks are fakes; nothing touches a real display or network.
import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/remote_session.dart';
import 'package:multitap_client/data/session_resume.dart';
import 'package:multitap_client/data/udp_probe.dart';
import 'package:multitap_client/ui/remote_view.dart';

import 'display_change_robustness_test.dart' show mockWindow;
import 'display_remote_test.dart' show machine;
import 'remote_session_test.dart' show SessionSocket, packet;
import 'session_recovery_test.dart'
    show ManualClock, RecoveryMedia, connected, selectedOptions;

const sessionId = 'qa-session';
final tokenA = 'A' * 43, tokenB = 'B' * 43;

class Dials {
  final calls = <String>[];
  final sockets = <SessionSocket>[];
  Object? failure;

  /// Holds the next dial until completed: the socket is being replaced.
  Completer<void>? gate;
  Future<WebSocket> call(Uri url, String token, String resumeToken) async {
    await gate?.future;
    // No expect() here: it runs inside the tester's pump.
    if (url.path != '/api/v1/sessions/$sessionId' ||
        token != 'fixture-only-token') {
      calls.add('wrong target');
    }
    calls.add(resumeToken);
    final error = failure;
    if (error != null) throw error;
    final socket = SessionSocket();
    sockets.add(socket);
    return socket;
  }
}

RemoteSession resumable(
  SessionSocket socket,
  Dials dials, {
  bool granted = true,
  Stopwatch? clock,
  bool cursor = false,
  bool scale = false,
  BrokerSessionReservation? reservation,
  UdpLegFactory? udp,
}) => RemoteSession(
  udpLegFactory: udp,
  connection: BrokerConnection(
    udpMedia: udp != null,
    sessionId: sessionId,
    reservation: reservation,
    webSocketUrl: Uri.parse(
      'wss://cloud.example.com/api/v1/sessions/$sessionId',
    ),
    options: selectedOptions,
    sessionResume: granted,
    resumeGraceMs: 15000,
    cursor: cursor,
    relativeMouse: cursor,
    cursorCompose: cursor,
    cursorEcho: cursor,
    caret: cursor,
    displayScaleControl: scale,
  ),
  token: 'fixture-only-token',
  media: RecoveryMedia(),
  clock: clock,
  dialer: (_, _) async => socket,
  resumeDialer: dials.call,
);

String message(
  String type, [
  String? token,
  bool retry = false,
  bool rebinds = false,
]) => jsonEncode({
  'type': type,
  'sessionId': sessionId,
  'token': ?token,
  if (retry) 'retry': true,
  if (token != null) 'graceMs': 15000,
  if (rebinds) 'udpRebindProtocol': 'udp-rebind-v1',
});

/// A UDP leg that only stands there.
class _Leg implements UdpLeg {
  @override
  dynamic noSuchMethod(Invocation invocation) => Future<UdpLegReading?>.value();
}

Future<void> streaming(
  WidgetTester t,
  RemoteSession session,
  SessionSocket socket, {
  String? token,
}) async {
  await connected(t, session, socket);
  if (token != null) {
    socket.incoming.add(message('session.resume.token', token));
  }
  for (var n = 0; n < 10 && !session.frameReady; n++) {
    await t.pump(const Duration(milliseconds: 1));
  }
  expect(session.frameReady, isTrue, reason: session.error);
}

Future<void> settle(WidgetTester t) async {
  for (var n = 0; n < 20; n++) {
    await t.pump(const Duration(milliseconds: 1));
  }
}

// One tick of the session's one-second watchdog at the manual clock's time.
Future<void> tick(WidgetTester t, ManualClock clock, int seconds) async {
  for (var n = 0; n < seconds; n++) {
    clock.now += 1000000;
    await t.pump(const Duration(seconds: 1));
    await settle(t);
  }
}

void main() {
  test(
    'Only the broker marker advertises resume; tokens and windows are bounded',
    () {
      expect(
        sessionResumeAdvertised({'sessionResumeProtocol': 'session-resume-v1'}),
        isTrue,
      );
      expect(
        sessionResumeAdvertised({'sessionResumeProtocol': 'session-resume-v2'}),
        isFalse,
      );
      expect(sessionResumeAdvertised(null), isFalse);
      expect(resumeToken(tokenA), tokenA);
      for (final bad in [null, 42, 'short', '${'A' * 42}=', 'A' * 44]) {
        expect(resumeToken(bad), isNull, reason: '$bad');
      }
      expect(validResumeGraceMs(15000), 15000);
      for (final bad in [999, 120001, 1.5, '15000', null]) {
        expect(validResumeGraceMs(bad), isNull, reason: '$bad');
      }
    },
  );

  test(
    'The statistics row describes the longest resume since the last row',
    () {
      final tally = ResumeTally();
      expect(tally.take(), isEmpty);
      tally.resumed(
        gapMs: 900,
        dials: 1,
        connected: (attempts: 1, elapsed: const Duration(milliseconds: 40)),
      );
      tally.resumed(
        gapMs: 9560,
        dials: 3,
        connected: (attempts: 2, elapsed: const Duration(milliseconds: 1080)),
      );
      tally.resumed(gapMs: 300, dials: 1);
      expect(tally.take(), {
        'resumes': 3,
        'resumeGapMs': 9560,
        'resumeDials': 3,
        'resumeConnects': 2,
        'resumeConnectMs': 1080,
      });
      expect(tally.take(), isEmpty);
      // A dialer that does not measure its connection leaves those two out.
      tally.resumed(gapMs: 0, dials: 1);
      expect(tally.take(), {'resumes': 1, 'resumeGapMs': 0, 'resumeDials': 1});
    },
  );

  test(
    'A grant carries its window; an unrequested or malformed grant is refused',
    () {
      final origin = Uri.parse('https://cloud.example.com');
      const id = 'f0e1d2c3-b4a5-4697-8879-6a5b4c3d2e1f';
      Map<String, dynamic> grant([Map<String, dynamic> extra = const {}]) => {
        'sessionId': id,
        'webSocketUrl': 'wss://cloud.example.com/api/v1/sessions/$id',
        'mode': 'stream',
        'transport': 'media-v1',
        ...extra,
      };
      const both = {
        'sessionResumeProtocol': 'session-resume-v1',
        'resumeGraceMs': 15000,
      };
      final granted = BrokerConnection.fromJson(
        grant(both),
        origin,
        requestedSessionResume: true,
      );
      expect(granted.sessionResume, isTrue);
      expect(granted.resumeGraceMs, 15000);
      expect(
        BrokerConnection.fromJson(
          grant(),
          origin,
          requestedSessionResume: true,
        ).sessionResume,
        isFalse,
      );
      expect(
        () => BrokerConnection.fromJson(grant(both), origin),
        throwsA(isA<BrokerException>()),
        reason: 'A grant this request did not ask for',
      );
      for (final bad in [
        {'sessionResumeProtocol': 'session-resume-v1'},
        {'sessionResumeProtocol': 'session-resume-v2', 'resumeGraceMs': 15000},
        {'resumeGraceMs': 15000},
        {'sessionResumeProtocol': 'session-resume-v1', 'resumeGraceMs': 500},
      ]) {
        expect(
          () => BrokerConnection.fromJson(
            grant(bad),
            origin,
            requestedSessionResume: true,
          ),
          throwsA(isA<BrokerException>()),
          reason: '$bad',
        );
      }
    },
  );

  testWidgets(
    'A lost socket is replaced with the broker token and the stream goes on',
    (t) async {
      final first = SessionSocket(), dials = Dials();
      final session = resumable(first, dials);
      await streaming(t, session, first, token: tokenA);
      final bytes = session.receivedBytes;
      unawaited(first.incoming.close()); // dropped without a close frame
      await settle(t);
      expect(
        dials.calls,
        [tokenA],
        reason:
            'closed=${session.closed} code=${session.diagnosticCode} error=${session.error}',
      );
      expect(session.closed, isFalse, reason: session.error);
      expect(
        first.wasClosed,
        isTrue,
        reason: 'The replaced socket stayed open',
      );
      final second = dials.sockets.single;
      second.incoming.add(message('session.resumed', tokenB));
      second.incoming.add(packet());
      await settle(t);
      expect(session.receivedBytes, greaterThan(bytes));
      expect(session.resuming, isFalse);
      expect(session.transportResumes, 1);
      // The watchdog's ping goes out on the new socket.
      await t.pump(const Duration(seconds: 1));
      await settle(t);
      expect(second.sent.any((event) => event['type'] == 'ping'), isTrue);
      // The next loss uses the rotated token.
      unawaited(second.incoming.close());
      await settle(t);
      expect(dials.calls, [tokenA, tokenB]);
      expect(session.closed, isFalse);
      expect(session.transportResumes, 2);
      await session.close();
      await settle(t);
    },
  );

  testWidgets(
    'A phone whose network is gone goes on over the next one, with the same stream',
    (t) async {
      final first = SessionSocket(), dials = Dials()..gate = Completer<void>();
      var releases = 0;
      final session = resumable(
        first,
        dials,
        reservation: BrokerSessionReservation(() async => releases++),
      );
      await streaming(t, session, first, token: tokenA);
      await settle(t);
      // The system says so; the socket itself has not noticed anything.
      unawaited(session.networkLost());
      await settle(t);
      expect(session.closed, isFalse, reason: session.diagnosticCode);
      expect(session.resuming, isTrue);
      // Said once more while the new socket is on its way: that one stays.
      await session.networkLost();
      await settle(t);
      dials.gate!.complete();
      await settle(t);
      expect(dials.calls, [tokenA]);
      expect(first.wasClosed, isTrue);
      final second = dials.sockets.single;
      second.incoming.add(message('session.resumed', tokenB));
      second.incoming.add(packet());
      await settle(t);
      expect(session.resuming, isFalse);
      expect(session.transportResumes, 1);
      // Back on the first network, and the other one goes.
      unawaited(session.networkLost());
      await settle(t);
      expect(dials.calls, [tokenA, tokenB]);
      expect(session.closed, isFalse, reason: session.diagnosticCode);
      expect(releases, 0, reason: 'the broker keeps the desktop for it');
      await session.close();
      await settle(t);
      expect(releases, 1);
      expect(session.diagnosticCode, 'client_stopped');
    },
  );

  // A server before 1.2.116 knows a UDP leg only where it was first: the
  // picture would go on to the network that is gone.
  for (final rebinds in [false, true]) {
    testWidgets(
      'With UDP a phone whose network is gone ${rebinds ? 'goes on' : 'connects again'} where the server ${rebinds ? 'gives the leg a new ticket' : 'cannot move the leg'}',
      (t) async {
        final first = SessionSocket(), dials = Dials();
        final session = resumable(first, dials, udp: _Leg.new);
        await streaming(t, session, first);
        first.incoming.add(
          message('session.resume.token', tokenA, true, rebinds),
        );
        await settle(t);
        first.incoming.add(
          jsonEncode({
            'type': 'udp.grant',
            'protocol': 'udp-media-v1',
            'relays': [
              {'host': '192.0.2.1', 'port': 18481},
            ],
            'id': base64.encode(List.filled(8, 1)),
            'ticket': base64.encode(List.filled(32, 2)),
            'expiresAt': 1793520000000,
          }),
        );
        await settle(t);
        unawaited(session.networkLost());
        await settle(t);
        expect(dials.calls, rebinds ? [tokenA] : isEmpty);
        expect(session.closed, !rebinds, reason: session.diagnosticCode);
        if (!rebinds) {
          expect(session.diagnosticCode, 'network_error');
          expect(session.canAutomaticallyReconnect, isTrue);
        }
        await session.close();
        await settle(t);
      },
    );
  }

  testWidgets(
    'Without another network the stream ends after the window, to be connected again',
    (t) async {
      final first = SessionSocket(), clock = ManualClock();
      final dials = Dials()..failure = const SocketException('no network');
      final session = resumable(first, dials, clock: clock);
      await streaming(t, session, first, token: tokenA);
      await settle(t);
      unawaited(session.networkLost());
      await settle(t);
      await tick(t, clock, 14);
      expect(session.closed, isFalse);
      expect(session.resuming, isTrue);
      await tick(t, clock, 2);
      expect(session.closed, isTrue);
      expect(session.canAutomaticallyReconnect, isTrue);
      expect(session.endedByHostLoss, isFalse);
    },
  );

  testWidgets(
    'A lost network ends a stream its broker cannot keep, as before',
    (t) async {
      final first = SessionSocket(), dials = Dials();
      final session = resumable(first, dials, granted: false);
      await streaming(t, session, first);
      unawaited(session.networkLost());
      await settle(t);
      expect(dials.calls, isEmpty);
      expect(session.closed, isTrue);
      expect(session.diagnosticCode, 'network_error');
      expect(session.canAutomaticallyReconnect, isTrue);
    },
  );

  testWidgets(
    'A window closed while its socket is being replaced still tells the broker over HTTP',
    (t) async {
      // The stop message has no socket to travel on at that moment. Without
      // the HTTP release the broker keeps the session, and the desktop, for
      // the whole resume window as if the line had only dropped.
      final first = SessionSocket(), dials = Dials()..gate = Completer<void>();
      var releases = 0;
      final session = resumable(
        first,
        dials,
        reservation: BrokerSessionReservation(() async => releases++),
      );
      await streaming(t, session, first, token: tokenA);
      unawaited(first.incoming.close());
      await settle(t);
      expect(session.resuming, isTrue, reason: session.diagnosticCode);
      expect(dials.calls, isEmpty, reason: 'The new socket is not there yet');
      await session.close();
      await settle(t);
      expect(session.closed, isTrue);
      expect(releases, 1);
      // The held dial comes through afterwards: nothing is resumed, its
      // socket does not stay open and the broker is not told twice.
      dials.gate!.complete();
      await settle(t);
      expect(releases, 1);
      expect(session.transportResumes, 0);
      expect(dials.sockets.every((socket) => socket.wasClosed), isTrue);
    },
  );

  testWidgets(
    'A failed stream that is closed while its socket is being replaced is not released as the user\'s own stop',
    (t) async {
      // close(notifyHost: false) is the app's path for a session the broker
      // already ended: it must stay without the release.
      final first = SessionSocket(), dials = Dials()..gate = Completer<void>();
      var releases = 0;
      final session = resumable(
        first,
        dials,
        reservation: BrokerSessionReservation(() async => releases++),
      );
      await streaming(t, session, first, token: tokenA);
      unawaited(first.incoming.close());
      await settle(t);
      await session.close(notifyHost: false);
      await settle(t);
      expect(releases, 0);
      dials.gate!.complete();
      await settle(t);
    },
  );

  testWidgets(
    'resume-retry-v1: a new socket lost before it brought anything is asked for again with the same token',
    (t) async {
      final first = SessionSocket(), dials = Dials(), clock = ManualClock();
      final session = resumable(first, dials, clock: clock);
      await streaming(t, session, first);
      first.incoming.add(message('session.resume.token', tokenA, true));
      await settle(t);
      unawaited(first.incoming.close());
      await settle(t);
      expect(dials.calls, [tokenA]);
      // The new socket is gone before session.resumed arrived on it.
      unawaited(dials.sockets.last.incoming.close());
      await settle(t);
      expect(dials.calls, [tokenA], reason: 'Not at once again');
      expect(session.resuming, isTrue);
      await t.pump(const Duration(milliseconds: 250));
      await settle(t);
      expect(dials.calls, [tokenA, tokenA]);
      expect(session.closed, isFalse, reason: session.diagnosticCode);
      // This one is heard: the next token, and this client is heard at once.
      final heard = dials.sockets.last;
      heard.incoming.add(message('session.resumed', tokenB, true));
      heard.incoming.add(packet());
      await settle(t);
      expect(heard.sent.where((event) => event['type'] == 'ping'), hasLength(1));
      unawaited(heard.incoming.close());
      await settle(t);
      expect(dials.calls, [tokenA, tokenA, tokenB]);
      // A path that takes every socket and brings nothing ends with the
      // window that began with the first of them.
      for (var n = 0; n < 20 && !session.closed; n++) {
        unawaited(dials.sockets.last.incoming.close());
        clock.now += 1000000;
        await t.pump(const Duration(seconds: 1));
        await settle(t);
      }
      expect(session.closed, isTrue);
      expect(dials.calls.length, lessThan(22));
      expect(dials.calls.skip(2).toSet(), {tokenB});
    },
  );

  testWidgets(
    'resume-retry-v1: a new socket that stays silent lost the answer and is replaced within the window',
    (t) async {
      for (final retry in [true, false]) {
        final first = SessionSocket(), dials = Dials(), clock = ManualClock();
        final session = resumable(first, dials, clock: clock);
        await streaming(t, session, first);
        first.incoming.add(message('session.resume.token', tokenA, retry));
        await settle(t);
        // The path dies without a word, and so does the new socket on it.
        await tick(t, clock, 6);
        expect(dials.calls, [tokenA], reason: 'retry=$retry');
        await tick(t, clock, 6);
        if (!retry) {
          // A broker that takes the token once: not asked again.
          expect(dials.calls, [tokenA]);
          await session.close();
          await settle(t);
          continue;
        }
        expect(dials.calls, [tokenA, tokenA]);
        expect(dials.sockets.first.wasClosed, isTrue);
        expect(session.closed, isFalse, reason: session.diagnosticCode);
        final heard = dials.sockets.last;
        heard.incoming.add(message('session.resumed', tokenB, true));
        heard.incoming.add(packet());
        await settle(t);
        expect(session.resuming, isFalse);
        // A path that stays dead ends with its window, not with one dial.
        for (var n = 0; n < 40 && !session.closed; n++) {
          await tick(t, clock, 1);
        }
        expect(session.closed, isTrue);
        final asked = dials.calls.skip(2).toList();
        expect(asked.toSet(), {tokenB});
        expect(asked.length, inInclusiveRange(2, 5));
      }
    },
  );

  testWidgets(
    'resume-retry-v1: the answer is also missed while the Host is away; its silence is not',
    (t) async {
      final first = SessionSocket(), dials = Dials(), clock = ManualClock();
      final session = resumable(first, dials, clock: clock);
      await streaming(t, session, first);
      first.incoming.add(message('session.resume.token', tokenA, true));
      first.incoming.add(message('session.resuming'));
      await settle(t);
      // The Host is away: the broker has nothing to say, and that is no loss.
      await tick(t, clock, 12);
      expect(dials.calls, isEmpty);
      unawaited(first.incoming.close());
      await settle(t);
      expect(dials.calls, [tokenA]);
      // The new socket stands and stays silent: its answer is lost.
      await tick(t, clock, 6);
      expect(dials.calls, [tokenA, tokenA]);
      expect(session.closed, isFalse, reason: session.diagnosticCode);
      final heard = dials.sockets.last;
      heard.incoming.add(message('session.resumed', tokenB, true));
      heard.incoming.add(message('session.resuming'));
      await settle(t);
      await tick(t, clock, 8);
      expect(dials.calls, [tokenA, tokenA], reason: 'heard: silence is fine');
      heard.incoming.add(message('session.resumed'));
      heard.incoming.add(packet());
      await settle(t);
      expect(session.resuming, isFalse);
      expect(session.closed, isFalse, reason: session.diagnosticCode);
      await session.close();
      await settle(t);
    },
  );

  test('A resume asks four times a second for 8 s, then twice', () {
    for (final (ms, pause) in [
      (0, 250),
      (1200, 250),
      (7999, 250),
      (8000, 500),
      (14999, 500),
    ]) {
      expect(
        resumeDialPause(Duration(milliseconds: ms)),
        Duration(milliseconds: pause),
        reason: '$ms ms',
      );
    }
  });

  testWidgets(
    'A server that is away for a second is met within a quarter of a second of its return',
    (t) async {
      final first = SessionSocket(), clock = ManualClock();
      // What a proxy says while there is no server behind it.
      final dials = Dials()
        ..failure = const WebSocketException('not upgraded', 502);
      final session = resumable(first, dials, clock: clock);
      await streaming(t, session, first, token: tokenA);
      Future<void> quarter() async {
        clock.now += 250000;
        await t.pump(const Duration(milliseconds: 250));
        await settle(t);
      }

      unawaited(first.incoming.close());
      await settle(t);
      expect(dials.calls.length, 1, reason: 'at once');
      for (var n = 1; n <= 5; n++) {
        await quarter();
        expect(dials.calls.length, 1 + n);
        expect(session.resuming, isTrue);
      }
      // Back after 1.3 s: the dial at 1.5 s goes through.
      dials.failure = null;
      await quarter();
      expect(dials.calls.length, 7);
      final second = dials.sockets.single;
      second.incoming.add(message('session.resumed', tokenB));
      second.incoming.add(packet());
      await settle(t);
      expect(session.resuming, isFalse);
      expect(session.closed, isFalse, reason: session.diagnosticCode);
      await session.close();
      await settle(t);
    },
  );

  test('resume-retry-v1: only the broker says that a session is gone', () {
    Object answered(int status) =>
        WebSocketException('not upgraded', status);
    for (final status in [401, 403, 404, 409]) {
      expect(resumeRefused(answered(status)), isTrue, reason: '$status');
    }
    for (final status in [500, 502, 503, 504]) {
      expect(resumeRefused(answered(status)), isFalse, reason: '$status');
    }
    expect(resumeRefused(const WebSocketException('cut off')), isFalse);
    expect(resumeRefused(const SocketException('no network')), isFalse);
    expect(resumeRefused(TimeoutException('no answer')), isFalse);
  });

  testWidgets(
    'Cursor and caret requests the outage swallowed go again once it is back',
    (t) async {
      final first = SessionSocket(), dials = Dials();
      final session = resumable(first, dials, cursor: true);
      await streaming(t, session, first, token: tokenA);
      List<Object?> sent(SessionSocket socket, String type) => [
        for (final event in socket.sent)
          if (event['type'] == type) event['on'],
      ];
      // Nothing used yet: a return sends none of them.
      first.incoming.add(message('session.resuming'));
      await settle(t);
      first.incoming.add(message('session.resumed'));
      await settle(t);
      for (final type in ['cursor.compose', 'cursor.echo', 'caret.watch']) {
        expect(sent(first, type), isEmpty, reason: type);
      }
      expect(session.composeCursor(true), isTrue);
      expect(session.echoCursor(true), isTrue);
      expect(session.watchCaret(true), isTrue);
      expect(sent(first, 'cursor.compose'), [true]);
      // The socket is lost; while it is replaced nothing can be sent, and
      // the lock and the caret are let go.
      final gate = dials.gate = Completer<void>();
      unawaited(first.incoming.close());
      await settle(t);
      expect(session.resuming, isTrue);
      expect(session.composeCursor(false), isTrue);
      expect(session.watchCaret(false), isTrue);
      gate.complete();
      await settle(t);
      final second = dials.sockets.single;
      second.incoming.add(message('session.resumed', tokenB));
      second.incoming.add(packet());
      await settle(t);
      expect(session.resuming, isFalse);
      expect(sent(second, 'cursor.compose'), [false]);
      expect(sent(second, 'cursor.echo'), [true]);
      expect(sent(second, 'caret.watch'), [false]);
      // The Host is away: the broker drops what it is sent meanwhile.
      second.incoming.add(message('session.resuming'));
      await settle(t);
      expect(session.composeCursor(true), isTrue);
      second.incoming.add(message('session.resumed'));
      await settle(t);
      expect(sent(second, 'cursor.compose'), [false, true, true]);
      expect(session.closed, isFalse, reason: session.diagnosticCode);
      await session.close();
      await settle(t);
    },
  );

  testWidgets(
    'A scale chosen while the socket is replaced goes on the new one',
    (t) async {
      final first = SessionSocket(), dials = Dials();
      final session = resumable(first, dials, scale: true);
      await streaming(t, session, first, token: tokenA);
      List<Object?> scales(SessionSocket socket) => [
        for (final event in socket.sent)
          if (event['type'] == 'display.scale') event['scale'],
      ];
      final gate = dials.gate = Completer<void>();
      unawaited(first.incoming.close());
      await settle(t);
      expect(session.resuming, isTrue);
      expect(session.requestDisplayScale(150), isTrue);
      expect(scales(first), isEmpty);
      gate.complete();
      await settle(t);
      final second = dials.sockets.single;
      second.incoming.add(message('session.resumed', tokenB));
      second.incoming.add(packet());
      await settle(t);
      expect(session.resuming, isFalse);
      expect(scales(second), [150]);
      expect(session.closed, isFalse, reason: session.diagnosticCode);
      await session.close();
      await settle(t);
    },
  );

  testWidgets(
    'A deliberate end, a refused resume, no grant or no token end the session as before',
    (t) async {
      {
        // The broker closed the socket with its reason: no resume.
        final socket = SessionSocket()..closeReason = 'client_backpressure';
        final dials = Dials(), session = resumable(socket, dials);
        await streaming(t, session, socket, token: tokenA);
        unawaited(socket.incoming.close());
        await settle(t);
        expect(dials.calls, isEmpty);
        expect(session.closed, isTrue);
        expect(session.diagnosticCode, 'client_backpressure');
      }
      {
        // The broker refused the token: one attempt, then the ordinary failure.
        final socket = SessionSocket(),
            dials = Dials()..failure = const WebSocketException('refused', 401);
        final session = resumable(socket, dials);
        await streaming(t, session, socket, token: tokenA);
        unawaited(socket.incoming.close());
        await settle(t);
        expect(dials.calls, [tokenA]);
        expect(session.closed, isTrue);
        expect(session.diagnosticCode, 'relay_closed');
      }
      {
        // A connection without the grant ignores a token and never resumes.
        final socket = SessionSocket(), dials = Dials();
        final session = resumable(socket, dials, granted: false);
        await streaming(t, session, socket, token: tokenA);
        unawaited(socket.incoming.close());
        await settle(t);
        expect(dials.calls, isEmpty);
        expect(session.closed, isTrue);
      }
      {
        // No token yet: nothing to resume with.
        final socket = SessionSocket(), dials = Dials();
        final session = resumable(socket, dials);
        await streaming(t, session, socket);
        unawaited(socket.incoming.close());
        await settle(t);
        expect(dials.calls, isEmpty);
        expect(session.closed, isTrue);
      }
    },
  );

  testWidgets(
    'While the Host is away the picture stays and nothing times out',
    (t) async {
      final clock = ManualClock(), socket = SessionSocket(), dials = Dials();
      final session = resumable(socket, dials, clock: clock);
      await streaming(t, session, socket, token: tokenA);
      socket.incoming.add(message('session.resuming'));
      await settle(t);
      expect(session.resuming, isTrue);
      await tick(t, clock, 30);
      expect(session.closed, isFalse, reason: session.diagnosticCode);
      expect(dials.calls, isEmpty, reason: 'An open socket was replaced');
      socket.incoming.add(message('session.resumed'));
      await settle(t);
      expect(session.resuming, isFalse);
      await tick(t, clock, 10);
      expect(session.closed, isFalse, reason: session.diagnosticCode);
      // Afterwards the ordinary watchdogs apply again (the silence first
      // replaces the socket once, then the video timeout ends the stream).
      await tick(t, clock, 15);
      expect(session.closed, isTrue);
      expect(dials.calls, [tokenA]);
    },
  );

  testWidgets('A silent socket is replaced once while the stream waits', (
    t,
  ) async {
    final clock = ManualClock(), socket = SessionSocket(), dials = Dials();
    final session = resumable(socket, dials, clock: clock);
    await streaming(t, session, socket, token: tokenA);
    await tick(t, clock, 4);
    expect(dials.calls, isEmpty, reason: 'Resumed before the silence bound');
    await tick(t, clock, 3);
    expect(dials.calls, [tokenA]);
    expect(session.closed, isFalse, reason: session.error);
    expect(socket.wasClosed, isTrue);
    await session.close();
    await settle(t);
  });

  testWidgets(
    'The remote window shows one short line while the stream resumes',
    (t) async {
      t.view.physicalSize = const Size(800, 600);
      t.view.devicePixelRatio = 1;
      addTearDown(t.view.reset);
      await mockWindow(t);
      final socket = SessionSocket(), dials = Dials();
      final session = resumable(socket, dials);
      await t.pumpWidget(
        MaterialApp(
          home: RemoteView(machine: machine(1), load: () async => session),
        ),
      );
      await t.pump();
      await t.pump();
      try {
        socket.incoming.add(message('session.resume.token', tokenA));
        socket.incoming.add(
          jsonEncode({
            'type': 'stream.info',
            'codec': 'h264',
            'width': 1280,
            'height': 720,
          }),
        );
        await settle(t);
        socket.incoming.add(packet());
        await settle(t);
        expect(session.frameReady, isTrue, reason: session.error);
        expect(find.byKey(const Key('resume-veil')), findsNothing);
        socket.incoming.add(message('session.resuming'));
        await t.pump(const Duration(milliseconds: 300));
        await settle(t);
        expect(find.byKey(const Key('resume-veil')), findsOneWidget);
        expect(find.text('다시 연결 중'), findsOneWidget);
        socket.incoming.add(message('session.resumed'));
        await settle(t);
        expect(find.byKey(const Key('resume-veil')), findsNothing);
      } finally {
        await t.pumpWidget(const SizedBox());
        unawaited(session.close());
        await t.pump(const Duration(seconds: 3));
      }
    },
  );
}
