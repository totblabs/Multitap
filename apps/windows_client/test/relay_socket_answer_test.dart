// resume-retry-v1 (relay_socket.dart): the answer to an upgrade that may be
// repeated is waited for only as long as [answerWithin] from the moment the
// connection stands; every other dial waits as before. Loopback only.
import 'dart:async';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_transport.dart';
import 'package:multitap_client/data/desktop_watch.dart';
import 'package:multitap_client/data/relay_socket.dart';

void main() {
  late HttpServer server;
  late Uri origin;
  late ({void Function() release}) approval;
  var upgrades = 0;
  Duration? delay;
  late Completer<HttpRequest> dialled;

  setUp(() async {
    BrokerTransport.clear();
    upgrades = 0;
    delay = Duration.zero;
    dialled = Completer();
    server = await HttpServer.bind(InternetAddress.loopbackIPv4, 0);
    origin = Uri.parse('http://127.0.0.1:${server.port}');
    final approved = BrokerTransport.approve(origin, origin.origin);
    approval = (release: approved.release);
    server.listen((request) async {
      if (request.uri.path == '/healthz') {
        request.response.headers.contentType = ContentType.json;
        request.response.write(
          '{"service":"multitap-broker","status":"ok",'
          '"authentication":"id-password","media":"relay-v1",'
          '"version":"1.0.9","transport":{"protocol":"broker-transport-v1",'
          '"publicOrigin":"${origin.origin}","scheme":"http",'
          '"allowInsecureHttp":true,"directTls":false}}',
        );
        await request.response.close();
        return;
      }
      upgrades++;
      if (!dialled.isCompleted) dialled.complete(request);
      final wait = delay;
      if (wait == null) return; // the answer is lost
      await Future<void>.delayed(wait);
      (await WebSocketTransformer.upgrade(request)).listen((_) {});
    });
  });
  tearDown(() async {
    approval.release();
    BrokerTransport.clear();
    await server.close(force: true);
  });

  Future<WebSocket> dial({Duration? answerWithin}) => connectRelaySocket(
    Uri.parse('ws://127.0.0.1:${server.port}/api/v1/sessions/x'),
    'fixture-only-token',
    origin: origin,
    answerWithin: answerWithin,
  );

  test('a lost answer ends the wait; the next dial goes through', () async {
    delay = null;
    final clock = Stopwatch()..start();
    await expectLater(
      dial(answerWithin: const Duration(milliseconds: 400)),
      throwsA(isA<TimeoutException>()),
    );
    expect(clock.elapsedMilliseconds, inInclusiveRange(350, 4000));
    delay = Duration.zero;
    final socket = await dial(answerWithin: const Duration(milliseconds: 400));
    expect(socket.readyState, WebSocket.open);
    expect(upgrades, 2);
    // The limit is for the answer: an open socket is not touched by it.
    await Future<void>.delayed(const Duration(milliseconds: 600));
    expect(socket.readyState, WebSocket.open);
    await socket.close();
  });

  // The server sends only what is asked for here (desktop-events.mjs): a name
  // that is left out goes missing in the app without any other sign.
  test('the live channel asks for all that the app reads from it', () async {
    delay = null; // only the question is looked at
    final watch = BrokerDesktopWatch(origin: origin, token: 'fixture-only-token')
      ..start();
    final request = await dialled.future.timeout(const Duration(seconds: 20));
    expect(request.uri.path, '/api/v1/events');
    expect(
      request.headers.value('x-totb-live'),
      'resources,catalog,notices,devices',
    );
    await watch.close();
  });

  test('without a limit a slow answer is waited for', () async {
    delay = const Duration(milliseconds: 700);
    final socket = await dial();
    expect(socket.readyState, WebSocket.open);
    await socket.close();
  });
}
