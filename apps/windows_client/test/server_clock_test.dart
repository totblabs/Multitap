import 'dart:convert';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/broker_transport.dart';
import 'package:multitap_client/data/notices.dart';
import 'package:multitap_client/data/server_clock.dart';
import 'package:multitap_client/models/host_update.dart';

// The clock of a PC can be hours off. The times the server sends are judged
// by the server's clock, read from its answers.

void main() {
  setUp(forgetServerTime);
  tearDown(() {
    forgetServerTime();
    BrokerTransport.clear();
  });
  Map<String, Object> health(Uri origin) => {
    'service': 'multitap-broker',
    'status': 'ok',
    'authentication': 'id-password',
    'media': 'relay-v1',
    'version': '1.0.9',
    'transport': {
      'protocol': 'broker-transport-v1',
      'publicOrigin': origin.origin,
      'scheme': 'http',
      'allowInsecureHttp': true,
      'directTls': false,
    },
  };
  Duration off() => serverNow().difference(DateTime.now());

  test(
    'the Date of an answer gives the difference; a few seconds are none',
    () {
      final now = DateTime.utc(2026, 12, 20, 3);
      noteServerTime(
        HttpDate.format(now.subtract(const Duration(hours: 17))),
        now: now,
      );
      expect(off().inMinutes, inInclusiveRange(-1020, -1019));
      for (final bad in [null, '', 'yesterday', '2026-12-20']) {
        noteServerTime(bad, now: now);
        expect(off().inMinutes, lessThan(-1018), reason: '$bad says nothing');
      }
      noteServerTime(
        HttpDate.format(now.add(const Duration(minutes: 5))),
        now: now,
      );
      expect(off().inSeconds, inInclusiveRange(299, 301));
      // The PC's clock was set right.
      noteServerTime(
        HttpDate.format(now.subtract(const Duration(seconds: 3))),
        now: now,
      );
      expect(off().inSeconds, 0);
    },
  );

  test('a notice for the next five minutes shows on a PC whose clock is 17 hours ahead', () async {
    final server = await HttpServer.bind(InternetAddress.loopbackIPv4, 0);
    addTearDown(() => server.close(force: true));
    final origin = Uri.parse('http://127.0.0.1:${server.port}');
    final there = DateTime.now().toUtc().subtract(const Duration(hours: 17));
    server.listen((request) async {
      request.response.headers
        ..contentType = ContentType.json
        ..date = there;
      request.response.write(
        jsonEncode(
          request.uri.path == '/healthz'
              ? health(origin)
              : {
                  'protocol': noticeProtocol,
                  'notices': [
                    {
                      'id': '1'.padLeft(32, '0'),
                      'kind': 'maintenance',
                      'title': 'Restart',
                      'body': 'Save your work.',
                      'sentAt': there.toIso8601String(),
                      'expiresAt': there
                          .add(const Duration(minutes: 5))
                          .toIso8601String(),
                      'scheduledAt': there
                          .add(const Duration(minutes: 5))
                          .toIso8601String(),
                      'seen': false,
                    },
                  ],
                },
        ),
      );
      await request.response.close();
    });
    BrokerTransport.approve(origin, origin.origin);
    final api = HttpBrokerApi(origin: origin);
    addTearDown(api.close);
    final center = NoticeCenter(api: api, token: 't');
    addTearDown(center.dispose);
    await center.refresh();
    expect(center.banner, isNotNull);
    expect(noticeWhen(center.banner!, serverNow()), isNot(contains(':')));
  });

  test('an update the Host just reported is recent by the server clock', () {
    final now = DateTime.now().toUtc();
    noteServerTime(
      HttpDate.format(now.subtract(const Duration(hours: 17))),
      now: now,
    );
    final state = HostUpdateState(
      present: true,
      operation: HostUpdateOperation(
        status: 'installing',
        targetVersion: '1.2.3',
        checkedAt: now.subtract(const Duration(hours: 17, minutes: 1)),
      ),
    );
    expect(state.restartLine(), isNotNull);
    forgetServerTime();
    expect(state.restartLine(), isNull);
  });
}
