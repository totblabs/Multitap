// The Windows app's own sign-in, connect and relay dial against the real broker code
// (broker.mjs), on an address without a port. Run before an app release: README.md.
import 'dart:convert';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/broker_probe.dart';
import 'package:multitap_client/data/relay_socket.dart';

void main() {
  test('sign in, connect and hear the Host through the broker', () async {
    final origin = Uri.parse('http://127.0.0.1');
    await probeBroker(origin, httpConsentOrigin: 'http://127.0.0.1');
    final api = HttpBrokerApi(origin: origin);
    final login = await api.login('probe', 'Probe-desk-1267');
    try {
      final desktop = (await api.desktops(login.token)).single;
      final connection = await api.connect(login.token, desktop.id);
      expect(connection.webSocketUrl.hasPort, isFalse);
      final socket = await connectRelaySocket(
        connection.webSocketUrl,
        login.token,
      );
      final info = await socket
          .firstWhere((m) => m is String && m.contains('stream.info'))
          .timeout(const Duration(seconds: 8));
      expect((jsonDecode(info as String) as Map)['width'], 1280);
      await socket.close();
    } finally {
      await api.logout(login.token);
      api.close();
    }
  });

  // MULTITAP_QA_SERVER=https://host: the same dial over TLS. The token is made up,
  // so a reached server refuses it.
  final server = Platform.environment['MULTITAP_QA_SERVER'];
  test('a server over TLS is reached and refuses a made-up token', () async {
    final relay = Uri.parse(server!).replace(
      scheme: 'wss',
      path: '/api/v1/sessions/00000000-0000-4000-8000-000000000000',
    );
    await expectLater(
      connectRelaySocket(relay, 'made-up-token'),
      throwsA(
        isA<WebSocketException>().having(
          (e) => e.httpStatusCode,
          'status',
          401,
        ),
      ),
    );
  }, skip: server == null ? 'MULTITAP_QA_SERVER is not set' : false);
}
