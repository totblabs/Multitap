// Real shared session and Windows widgets; all sockets/media/reservations fake.
import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/broker_probe.dart';
import 'package:multitap_client/data/remote_session.dart';
import 'package:multitap_client/data/session_failure.dart';
import 'package:multitap_client/models/stream_options.dart';
import 'package:multitap_client/ui/remote_view.dart';

import 'display_change_robustness_test.dart' show ViewFixture, mockWindow;
import 'display_remote_test.dart' show machine;
import 'remote_session_test.dart' show SessionSocket, info;
import 'session_recovery_test.dart' show RecoveryMedia, session, connected;
import 'viewport_session_test.dart' show ResizeMedia;

/// The engine reports that its decoder stopped.
class StoppingMedia extends RecoveryMedia {
  bool failed = false;
  @override
  Future<Map<String, dynamic>> stats() async => {
    ...await super.stats(),
    if (failed) 'error': -1,
  };
}

void main() {
  for (final status in [503, 200, 401]) {
    testWidgets(
      'Windows server_stopping ${status == 503 ? 'outwaits HTTP503' : 'stops on HTTP$status'} in its first refresh',
      (t) async {
        t.view.physicalSize = const Size(800, 600);
        t.view.devicePixelRatio = 1;
        addTearDown(t.view.reset);
        await mockWindow(t);
        final fixtures = <ViewFixture>[], released = <String>[];
        ViewFixture create() {
          final socket = SessionSocket(), media = ResizeMedia();
          final id = 'gateway-${fixtures.length}';
          final current = RemoteSession(
            connection: BrokerConnection(
              sessionId: id,
              webSocketUrl: Uri.parse('wss://fixture.invalid/sessions/$id'),
              reservation: BrokerSessionReservation(
                () async => released.add(id),
              ),
              epochMedia: true,
              viewportProvisioning: true,
              options: const StreamOptions(),
            ),
            token: 'fixture-only',
            media: media,
            dialer: (_, _) async => socket,
          );
          final fixture = ViewFixture(socket, media, current);
          fixtures.add(fixture);
          return fixture;
        }

        final first = create();
        var reads = 0, reconnects = 0;
        await t.pumpWidget(
          MaterialApp(
            home: RemoteView(
              machine: machine(1),
              load: () async => first.session,
              onRefreshDesktop: () async {
                if (++reads == 2) {
                  throw BrokerException(
                    status == 401 ? 'session_expired' : 'invalid_response',
                    status,
                  );
                }
                return machine(1);
              },
              onReconnect: (_) async {
                expect(released, ['gateway-0']);
                reconnects++;
                return create().session;
              },
            ),
          ),
        );
        await t.pump();
        await t.pump();
        try {
          await first.initialFrame(t);
          first.socket.incoming.add(
            jsonEncode({'type': 'session.ended', 'reason': 'server_stopping'}),
          );
          for (var pass = 0; pass < 40 && reconnects == 0; pass++) {
            await t.pump(const Duration(milliseconds: 100));
          }
          expect(first.session.diagnosticCode, 'server_stopping');
          expect(reconnects, status == 503 ? 1 : 0);
          expect(reads, status == 503 ? 3 : 2);
          expect(released, [
            'gateway-0',
          ], reason: 'Gateway polling cannot replay DELETE.');
          if (status == 503) {
            await t.pump();
            await fixtures.last.initialFrame(t);
          } else {
            await t.pump(const Duration(seconds: 31));
            expect(reconnects, 0);
            expect(reads, 2);
          }
        } finally {
          await t.pumpWidget(const SizedBox());
          for (final fixture in fixtures) {
            unawaited(fixture.session.close());
          }
          await t.pump(const Duration(seconds: 3));
          for (final fixture in fixtures) {
            await fixture.media.events.close();
          }
        }
      },
    );
  }

  test('Only known transient ends qualify; policy/protocol and ambiguous handshake errors do not', () {
    for (final code in [
      'relay_closed',
      'network_error',
      'host_timeout',
      'server_stopping',
    ]) {
      expect(SessionFailure.transientTransportEnd(code), isTrue, reason: code);
    }
    for (final code in [
      'authorization_revoked',
      'session_expired',
      'host_revoked',
      'clipboard_policy_changed',
      'taken_over',
      'invalid_control',
      'invalid_media',
      'invalid_stream_message',
      'host_protocol_rejected',
      'websocket_handshake_or_transport',
      'session_ended',
      'client_stopped',
      'PRIVATE_TEXT',
    ]) {
      expect(SessionFailure.transientTransportEnd(code), isFalse, reason: code);
    }
  });

  // The first dial has no socket to lose yet, but its way is cut like one:
  // by a proxy that reloads, or by a phone between two networks. What the
  // server itself says stays an end: its certificate, no upgrade.
  for (final (Object failure, cut) in [
    (const SocketException('PRIVATE_TEXT'), true),
    (const HandshakeException('Connection terminated during handshake'), true),
    (const HttpException('Connection reset by peer'), true),
    (const BrokerProbeException('connection_refused'), true),
    (
      const HandshakeException(
        'Handshake error in client',
        OSError('CERTIFICATE_VERIFY_FAILED: certificate has expired'),
      ),
      false,
    ),
    (const WebSocketException('PRIVATE_TEXT', 403), false),
    (const BrokerProbeException('wrong_server'), false),
  ]) {
    testWidgets(
      'A first dial that ends with $failure ${cut ? 'is cut by the network' : 'stays an end'}',
      (t) async {
        final media = RecoveryMedia();
        final current = RemoteSession(
          connection: BrokerConnection(
            sessionId: 'qa-session',
            webSocketUrl: Uri.parse('wss://fixture.invalid/sessions/qa'),
            options: const StreamOptions(),
          ),
          token: 'fixture-only',
          media: media,
          dialer: (_, _) async => throw failure,
        );
        unawaited(current.start());
        await t.pump();
        await t.pump();
        expect(current.closed, isTrue);
        expect(current.canAutomaticallyReconnect, cut);
        expect(current.diagnosticCode == 'network_error', cut);
        expect(current.endedByHostLoss, isFalse);
        expect(current.error, isNot(contains('PRIVATE_TEXT')));
        await media.events.close();
      },
    );
  }

  for (final code in [1002, 1003, 1007, 1008, 1010]) {
    testWidgets(
      'A protocol/policy close $code cannot automatically reconnect even without JSON',
      (t) async {
        final socket = SessionSocket()
          ..closeCode = code
          ..closeReason = 'PRIVATE_TEXT';
        final media = RecoveryMedia();
        final current = session(socket, media);
        await connected(t, current, socket);
        unawaited(socket.incoming.close());
        await t.pump();
        await t.pump();
        expect(current.diagnosticCode, 'relay_closed');
        expect(current.endedByHostLoss, isFalse);
        expect(current.canAutomaticallyReconnect, isFalse);
        expect(current.status, isNot(contains('PRIVATE_TEXT')));
        await current.close();
        await media.events.close();
      },
    );
  }

  // The relay's own close always brings a reason ('' when it gave none); a
  // socket failure or a frame Dart could not read ends with Dart's own code
  // and no reason (websocket_local_close_test.dart). Only the relay's refusal
  // stops the automatic reconnect.
  for (final code in [1002, 1007]) {
    for (final relaySent in [false, true]) {
      testWidgets(
        relaySent
            ? 'A $code close frame the relay sent without a reason cannot automatically reconnect'
            : 'A $code Dart set itself after a socket failure can automatically reconnect',
        (t) async {
          final socket = SessionSocket()
            ..closeCode = code
            ..closeReason = relaySent ? '' : null;
          final media = RecoveryMedia();
          final current = session(socket, media);
          await connected(t, current, socket);
          unawaited(socket.incoming.close());
          await t.pump();
          await t.pump();
          expect(current.diagnosticCode, 'relay_closed');
          expect(current.endedByHostLoss, isFalse);
          expect(current.canAutomaticallyReconnect, !relaySent);
          await current.close();
          await media.events.close();
        },
      );
    }
  }

  for (final reason in [
    'authorization_revoked',
    'clipboard_policy_changed',
    'taken_over',
    'invalid_control',
  ]) {
    testWidgets('An explicit decision $reason stays stopped', (t) async {
      final socket = SessionSocket(), media = RecoveryMedia();
      final current = session(socket, media);
      await connected(t, current, socket);
      socket.incoming.add(
        jsonEncode({'type': 'session.ended', 'reason': reason}),
      );
      await t.pump();
      await t.pump();
      expect(current.closed, isTrue);
      expect(current.canAutomaticallyReconnect, isFalse);
      final firstCause = current.diagnosticCode;
      await current.networkLost();
      expect(
        current.diagnosticCode,
        firstCause,
        reason: 'OS notification cannot erase the authoritative end.',
      );
      await media.events.close();
    });
  }

  for (final shown in [true, false]) {
    testWidgets(
      shown
          ? 'A decoder that stops after the first picture is started again by a new connection'
          : 'A stream the decoder never showed stays an end',
      (t) async {
        final socket = SessionSocket(), media = StoppingMedia()..failed = !shown;
        final current = session(socket, media);
        if (shown) {
          await connected(t, current, socket);
        } else {
          unawaited(current.start());
          await t.pump();
          socket.incoming.add(jsonEncode(info));
          await t.pump();
        }
        for (var i = 0; i < 30 && !current.closed; i++) {
          await t.pump(const Duration(milliseconds: 100));
          media.failed = media.failed || current.hasPresentedFrame;
        }
        expect(current.closed, isTrue);
        expect(current.diagnosticCode, 'decoder_failed');
        expect(current.hasPresentedFrame, shown);
        expect(current.decoderLost, shown);
        expect(current.canAutomaticallyReconnect, shown);
        expect(current.endedByHostLoss, isFalse);
        await media.events.close();
      },
    );
  }

  // The desktop's side says that it has no more pictures: its graphics driver
  // was reset, its capture or its encoder ended.
  for (final (reason, shown, again) in [
    ('capture_failed', true, true),
    ('encoder_failed', true, true),
    ('capture_failed', false, false),
    ('encoder_failed', false, false),
    ('worker_failed', true, false),
  ]) {
    testWidgets(
      '$reason ${shown ? 'after' : 'before'} the first picture ${again ? 'is answered by a new connection' : 'stays an end'}',
      (t) async {
        final socket = SessionSocket(), media = RecoveryMedia();
        final current = session(socket, media);
        if (shown) {
          await connected(t, current, socket);
        } else {
          unawaited(current.start());
          await t.pump();
          socket.incoming.add(jsonEncode(info));
          await t.pump();
        }
        socket.incoming.add(
          jsonEncode({
            'type': 'stream.unavailable',
            'sessionId': current.connection.sessionId,
            'reason': reason,
          }),
        );
        await t.pump();
        await t.pump();
        expect(current.closed, isTrue);
        expect(current.diagnosticCode, reason);
        expect(current.hasPresentedFrame, shown);
        expect(current.canAutomaticallyReconnect, again);
        expect(current.decoderLost, isFalse);
        expect(current.endedByHostLoss, isFalse);
        await media.events.close();
      },
    );
  }

  testWidgets(
    'Observed network loss is retryable without a Host-loss claim; an explicit stop is not',
    (t) async {
      final socket = SessionSocket(), media = RecoveryMedia();
      final current = session(socket, media);
      await connected(t, current, socket);
      await current.networkLost();
      expect(current.diagnosticCode, 'network_error');
      expect(current.endedByHostLoss, isFalse);
      expect(current.canAutomaticallyReconnect, isTrue);
      await current.close();
      expect(current.diagnosticCode, 'network_error');
      await media.events.close();
      final stoppedSocket = SessionSocket(), stoppedMedia = RecoveryMedia();
      final stopped = session(stoppedSocket, stoppedMedia);
      await connected(t, stopped, stoppedSocket);
      await stopped.close();
      expect(stopped.diagnosticCode, 'client_stopped');
      expect(stopped.canAutomaticallyReconnect, isFalse);
      await stoppedMedia.events.close();
    },
  );

  for (final (cause, code) in [
    ('bare EOF', 'relay_closed'),
    ('socket error', 'network_error'),
    ('failed capture', 'capture_failed'),
  ]) {
    testWidgets(
      'Windows $cause reconnects once with an exact old release and no Host claim',
      (t) async {
        t.view.physicalSize = const Size(800, 600);
        t.view.devicePixelRatio = 1;
        addTearDown(t.view.reset);
        await mockWindow(t);
        final fixtures = <ViewFixture>[], released = <String>[];
        ViewFixture create() {
          final socket = SessionSocket(), media = ResizeMedia();
          final id = 'transport-${fixtures.length}';
          final current = RemoteSession(
            connection: BrokerConnection(
              sessionId: id,
              webSocketUrl: Uri.parse('wss://fixture.invalid/sessions/$id'),
              reservation: BrokerSessionReservation(
                () async => released.add(id),
              ),
              epochMedia: true,
              viewportProvisioning: true,
              options: const StreamOptions(),
            ),
            token: 'fixture-only',
            media: media,
            dialer: (_, _) async => socket,
          );
          final fixture = ViewFixture(socket, media, current);
          fixtures.add(fixture);
          return fixture;
        }

        final first = create();
        var reconnects = 0;
        await t.pumpWidget(
          MaterialApp(
            home: RemoteView(
              machine: machine(1),
              load: () async => first.session,
              onRefreshDesktop: () async => machine(1),
              onReconnect: (_) async {
                expect(released, ['transport-0']);
                reconnects++;
                return create().session;
              },
            ),
          ),
        );
        await t.pump();
        await t.pump();
        try {
          void end(ViewFixture fixture) {
            switch (cause) {
              case 'socket error':
                fixture.socket.incoming.addError(
                  const SocketException('PRIVATE_TEXT'),
                );
              case 'failed capture':
                fixture.socket.incoming.add(
                  jsonEncode({
                    'type': 'stream.unavailable',
                    'sessionId': fixture.session.connection.sessionId,
                    'reason': code,
                  }),
                );
              default:
                unawaited(fixture.socket.incoming.close());
            }
          }

          await first.initialFrame(t);
          end(first);
          for (var pass = 0; pass < 12 && reconnects == 0; pass++) {
            await t.pump(const Duration(milliseconds: 100));
          }
          expect(first.session.endedByHostLoss, isFalse);
          expect(first.session.diagnosticCode, code);
          expect(reconnects, 1);
          await t.pump();
          expect(find.text('연결이 끊겨 다시 연결하고 있어요'), findsOneWidget);
          expect(find.text('Host 연결이 끊겨 다시 연결하고 있어요'), findsNothing);
          final second = fixtures.last;
          await t.pump();
          await second.initialFrame(t);
          end(second);
          await t.pump(const Duration(seconds: 2));
          await t.pump();
          expect(second.session.diagnosticCode, code);
          expect(
            reconnects,
            1,
            reason: 'The existing once-per-minute bound remains.',
          );
          expect(
            find.byKey(const Key('retry-remote-connection')),
            findsOneWidget,
          );
        } finally {
          await t.pumpWidget(const SizedBox());
          for (final fixture in fixtures) {
            unawaited(fixture.session.close());
          }
          await t.pump(const Duration(seconds: 3));
          for (final fixture in fixtures) {
            await fixture.media.events.close();
          }
        }
      },
    );
  }

  // After a network loss that outlasted the session's own watchdog, the
  // network can still be away when the window reconnects. Its takeover check
  // (a read-only question before the wait) is asked again within the
  // recovery's time, like the wait's own list reads; a refusal still stands.
  for (final kind in ['outwaits', 'refused', 'long', 'pressed', 'half an hour']) {
    testWidgets(switch (kind) {
      'outwaits' =>
        'A Windows reconnect asks its takeover check again while the network is still away',
      'refused' =>
        'A refusal in a Windows reconnect takeover check ends the reconnect at once',
      'long' =>
        'A Windows window whose network stays away for minutes connects again by itself once it is back',
      'pressed' =>
        'A Windows window that waits for the network connects at once at 다시 연결',
      _ => 'A Windows window waits half an hour for the network, not longer',
    }, (t) async {
      t.view.physicalSize = const Size(800, 600);
      t.view.devicePixelRatio = 1;
      addTearDown(t.view.reset);
      await mockWindow(t);
      final fixtures = <ViewFixture>[], released = <String>[];
      ViewFixture create() {
        final socket = SessionSocket(), media = ResizeMedia();
        final id = 'takeover-check-${fixtures.length}';
        final current = RemoteSession(
          connection: BrokerConnection(
            sessionId: id,
            webSocketUrl: Uri.parse('wss://fixture.invalid/sessions/$id'),
            reservation: BrokerSessionReservation(() async => released.add(id)),
            epochMedia: true,
            viewportProvisioning: true,
            options: const StreamOptions(),
          ),
          token: 'fixture-only',
          media: media,
          dialer: (_, _) async => socket,
        );
        final fixture = ViewFixture(socket, media, current);
        fixtures.add(fixture);
        return fixture;
      }

      final first = create();
      var reconnects = 0, checks = 0;
      var away = kind != 'outwaits' && kind != 'refused';
      await t.pumpWidget(
        MaterialApp(
          home: RemoteView(
            machine: machine(1),
            load: () async => first.session,
            onRefreshDesktop: () async => machine(1),
            onCheckTakeover: () async {
              final check = ++checks;
              if (check == 1) return;
              if (kind == 'refused') {
                throw const BrokerException('desktop_busy', 409);
              }
              if (away || check <= 3) {
                throw const BrokerException('network_error', 0, 'dns');
              }
            },
            onReconnect: (_) async {
              reconnects++;
              return create().session;
            },
          ),
        ),
      );
      await t.pump();
      await t.pump();
      final retry = find.byKey(const Key('retry-remote-connection'));
      try {
        await first.initialFrame(t);
        expect(checks, 1);
        first.socket.incoming.addError(const SocketException('PRIVATE_TEXT'));
        switch (kind) {
          case 'outwaits':
            for (var pass = 0; pass < 40 && reconnects == 0; pass++) {
              await t.pump(const Duration(milliseconds: 100));
            }
            expect(checks, 4);
            expect(reconnects, 1);
            await t.pump();
            expect(retry, findsNothing);
            await t.pump();
            await fixtures.last.initialFrame(t);
          case 'refused':
            for (var pass = 0; pass < 30; pass++) {
              await t.pump(const Duration(milliseconds: 100));
            }
            expect(checks, 2, reason: 'A refusal is not asked again.');
            expect(reconnects, 0);
          default:
            for (var pass = 0; pass < 50; pass++) {
              await t.pump(const Duration(milliseconds: 100));
            }
            expect(reconnects, 0);
            expect(checks, greaterThan(3));
            expect(retry, findsNothing, reason: 'Still within its time.');
            for (var pass = 0; pass < 30; pass++) {
              await t.pump(const Duration(seconds: 1));
            }
            // Its time is over: the card, and one quiet question every 5 s.
            const back = '돌아오면 자동으로 다시 연결해요.';
            expect(retry, findsOneWidget);
            expect(find.textContaining(back), findsOneWidget);
            final asked = checks;
            await t.pump(const Duration(minutes: 2));
            expect(checks, asked + 24);
            expect(reconnects, 0);
            expect(retry, findsOneWidget);
            if (kind == 'half an hour') {
              await t.pump(const Duration(minutes: 28));
              final last = checks;
              await t.pump(const Duration(minutes: 5));
              expect(checks, last, reason: 'Then nothing more is asked.');
              expect(retry, findsOneWidget);
              expect(find.textContaining(back), findsNothing);
              expect(find.textContaining('네트워크를 확인'), findsOneWidget);
            } else {
              away = false;
              if (kind == 'pressed') {
                await t.tap(retry);
                await t.pump();
              }
              for (var pass = 0; pass < 60 && reconnects == 0; pass++) {
                await t.pump(const Duration(milliseconds: 100));
              }
              expect(reconnects, 1);
              await t.pump();
              expect(retry, findsNothing);
              await t.pump();
              await fixtures.last.initialFrame(t);
              final over = checks;
              await t.pump(const Duration(seconds: 10));
              expect(checks, over, reason: 'Connected: no more questions.');
              expect(reconnects, 1);
            }
        }
      } finally {
        await t.pumpWidget(const SizedBox());
        for (final fixture in fixtures) {
          unawaited(fixture.session.close());
        }
        await t.pump(const Duration(seconds: 3));
        for (final fixture in fixtures) {
          await fixture.media.events.close();
        }
      }
    });
  }

  // A dropped stream's release (the broker's session cancel) may not get
  // through while the network is away. The relay then keeps the old session
  // until it notices the lost client, and the takeover check can see the
  // person's own dead session as one in use. It is sent again at every later
  // attempt, also one the person starts, until it gets through.
  testWidgets(
    'A dropped Windows stream whose release cannot get through is released again at every try until it does',
    (t) async {
      t.view.physicalSize = const Size(800, 600);
      t.view.devicePixelRatio = 1;
      addTearDown(t.view.reset);
      await mockWindow(t);
      final fixtures = <ViewFixture>[], steps = <String>[];
      var releaseFailures = 0, checkFailures = 0, reconnects = 0;
      ViewFixture create() {
        final socket = SessionSocket(), media = ResizeMedia();
        final id = 'unreleased-${fixtures.length}';
        final current = RemoteSession(
          connection: BrokerConnection(
            sessionId: id,
            webSocketUrl: Uri.parse('wss://fixture.invalid/sessions/$id'),
            reservation: BrokerSessionReservation(() async {
              if (releaseFailures > 0) {
                releaseFailures--;
                steps.add('release failed $id');
                throw const BrokerException('network_error');
              }
              steps.add('released $id');
            }),
            epochMedia: true,
            viewportProvisioning: true,
            options: const StreamOptions(),
          ),
          token: 'fixture-only',
          media: media,
          dialer: (_, _) async => socket,
        );
        final fixture = ViewFixture(socket, media, current);
        fixtures.add(fixture);
        return fixture;
      }

      final first = create();
      await t.pumpWidget(
        MaterialApp(
          home: RemoteView(
            machine: machine(1),
            load: () async => first.session,
            onRefreshDesktop: () async => machine(1),
            onCheckTakeover: () async {
              if (checkFailures > 0) {
                checkFailures--;
                steps.add('takeover check failed');
                throw const BrokerException('network_error', 0, 'dns');
              }
              steps.add('takeover check');
            },
            onReconnect: (_) async {
              if (++reconnects == 1) {
                steps.add('reconnect failed');
                throw const BrokerException('network_error');
              }
              steps.add('reconnect');
              return create().session;
            },
          ),
        ),
      );
      await t.pump();
      await t.pump();
      final retry = find.byKey(const Key('retry-remote-connection'));
      try {
        await first.initialFrame(t);
        expect(steps, ['takeover check']);
        steps.clear();
        // Its own close and the first try's release both fail.
        releaseFailures = 2;
        first.socket.incoming.addError(const SocketException('PRIVATE_TEXT'));
        for (var pass = 0; pass < 40 && reconnects == 0; pass++) {
          await t.pump(const Duration(milliseconds: 100));
        }
        await t.pump();
        await t.pump();
        expect(steps, [
          'release failed unreleased-0',
          'release failed unreleased-0',
          'takeover check',
          'reconnect failed',
        ]);
        expect(retry, findsOneWidget);
        steps.clear();
        await t.tap(retry);
        for (var pass = 0; pass < 40 && reconnects == 1; pass++) {
          await t.pump(const Duration(milliseconds: 100));
        }
        expect(steps, [
          'released unreleased-0',
          'takeover check',
          'reconnect',
        ], reason: 'Released before the takeover check asks.');
        await t.pump();
        await fixtures.last.initialFrame(t);
        steps.clear();
        // Lost again within the minute: 재연결 asks. The network is back
        // only after some questions: the release goes ahead of each of
        // them, and the one that gets an answer finds the lost session gone
        // instead of "connected somewhere else".
        final second = fixtures.last;
        releaseFailures = 4;
        checkFailures = 2;
        second.socket.incoming.addError(const SocketException('PRIVATE_TEXT'));
        for (var pass = 0; pass < 20 && retry.evaluate().isEmpty; pass++) {
          await t.pump(const Duration(milliseconds: 100));
        }
        await t.tap(retry);
        for (var pass = 0; pass < 60 && reconnects == 2; pass++) {
          await t.pump(const Duration(milliseconds: 100));
        }
        expect(steps, [
          'release failed unreleased-1',
          'release failed unreleased-1',
          'takeover check failed',
          'release failed unreleased-1',
          'takeover check failed',
          'release failed unreleased-1',
          'takeover check',
          'reconnect',
        ]);
        await t.pump();
        await fixtures.last.initialFrame(t);
        steps.clear();
        // A release that got through is not sent again.
        final retried = fixtures.first.session.connection.releaseAgain();
        await t.pump();
        await retried;
        expect(steps, isEmpty);
      } finally {
        await t.pumpWidget(const SizedBox());
        for (final fixture in fixtures) {
          unawaited(fixture.session.close());
        }
        await t.pump(const Duration(seconds: 3));
        for (final fixture in fixtures) {
          await fixture.media.events.close();
        }
      }
    },
  );
}
