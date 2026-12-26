// What a stream says when its dial is cut half way: the real dial
// (relay_socket.dart) against a loopback server that hangs up. The media is
// fake, and nothing leaves this machine.
import 'dart:async';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/broker_transport.dart';
import 'package:multitap_client/data/remote_session.dart';

import 'session_recovery_test.dart' show RecoveryMedia, selectedOptions;

void main() {
  late ServerSocket server;
  final heard = <int>[];

  /// The answer to the read-only probe before a dial over plain HTTP; null
  /// hangs up on it as well.
  String? health;

  setUp(() async {
    BrokerTransport.clear();
    heard.clear();
    health = null;
    server = await ServerSocket.bind(InternetAddress.loopbackIPv4, 0);
    server.listen((socket) {
      final said = <int>[];
      socket.listen((bytes) {
        heard.addAll(bytes);
        said.addAll(bytes);
        final request = String.fromCharCodes(said);
        final body = health;
        if (request.startsWith('GET /healthz') && body != null) {
          if (!request.contains('\r\n\r\n')) return;
          socket.write(
            'HTTP/1.1 200 OK\r\nContent-Type: application/json\r\n'
            'Content-Length: ${body.length}\r\nConnection: close\r\n\r\n$body',
          );
        }
        // Everything it said is read, so the end is an orderly one.
        unawaited(socket.close().catchError((Object _) {}));
      }, onError: (Object _) {});
    });
  });
  tearDown(() async {
    BrokerTransport.clear();
    await server.close();
  });

  Future<RemoteSession> dialled(String scheme) async {
    final media = RecoveryMedia();
    final session = RemoteSession(
      connection: BrokerConnection(
        sessionId: 'qa-session',
        webSocketUrl: Uri.parse(
          '$scheme://127.0.0.1:${server.port}/api/v1/sessions/qa-session',
        ),
        options: selectedOptions,
      ),
      token: 'fixture-only-token',
      media: media,
    );
    await session.start().timeout(const Duration(seconds: 20));
    await media.events.close();
    return session;
  }

  void cut(RemoteSession session) {
    expect(session.closed, isTrue);
    expect(session.diagnosticCode, 'network_error');
    expect(session.canAutomaticallyReconnect, isTrue);
    expect(session.endedByHostLoss, isFalse);
  }

  test('A dial cut in its TLS handshake is the network\'s', () async {
    cut(await dialled('wss'));
    expect(heard.first, 0x16, reason: 'a TLS handshake had begun');
  });

  test('A dial cut before the answer to its upgrade is the network\'s', () async {
    final origin = Uri.parse('http://127.0.0.1:${server.port}');
    final approval = BrokerTransport.approve(origin, origin.origin);
    addTearDown(approval.release);
    health =
        '{"service":"multitap-broker","status":"ok",'
        '"authentication":"id-password","media":"relay-v1",'
        '"version":"1.0.9","transport":{"protocol":"broker-transport-v1",'
        '"publicOrigin":"${origin.origin}","scheme":"http",'
        '"allowInsecureHttp":true,"directTls":false}}';
    cut(await dialled('ws'));
    expect(
      String.fromCharCodes(heard),
      contains('GET /api/v1/sessions/qa-session'),
    );
  });

  test('Over plain HTTP the probe before the dial is cut as well', () async {
    final origin = Uri.parse('http://127.0.0.1:${server.port}');
    final approval = BrokerTransport.approve(origin, origin.origin);
    addTearDown(approval.release);
    cut(await dialled('ws'));
    expect(String.fromCharCodes(heard), startsWith('GET /healthz'));
  });
}
