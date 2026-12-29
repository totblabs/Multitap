// app-monitoring-v1 on the wire: what the app's own HTTP code asks the server
// (paths, method, sign-in), and when it takes 모니터링 as offered.
// A local HTTP server answers; the real server's side is
// server/test/usage.test.mjs and tools/client-relay-qa.
import 'dart:convert';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/broker_transport.dart';
import 'package:multitap_client/data/usage_monitor.dart';

import 'helpers/usage_fixture.dart';

void main() {
  setUp(BrokerTransport.clear);
  tearDown(BrokerTransport.clear);

  late HttpServer server;
  late HttpBrokerApi api;
  final requests = <({String method, String path, String? bearer})>[];

  /// What `/api/v1/desktops` says it offers, and a refusal for the reads.
  Map<String, Object?>? features;
  (int, String)? refusal;

  setUp(() async {
    requests.clear();
    features = {'desktopOrganize': 1, 'monitoring': 1};
    refusal = null;
    server = await HttpServer.bind(InternetAddress.loopbackIPv4, 0);
    final origin = Uri.parse('http://127.0.0.1:${server.port}');
    final approval = BrokerTransport.approve(origin, origin.origin);
    server.listen((request) async {
      await request.drain<void>();
      // The path as it was sent, with its escapes.
      final path = request.uri.toString().split('?').first;
      if (path != '/healthz') {
        requests.add((
          method: request.method,
          path: path,
          bearer: request.headers.value(HttpHeaders.authorizationHeader),
        ));
      }
      request.response.headers.contentType = ContentType.json;
      Object body;
      if (path == '/healthz') {
        body = {
          'service': 'multitap-broker',
          'status': 'ok',
          'authentication': 'id-password',
          'media': 'relay-v1',
          'version': '1.2.123',
          'transport': {
            'protocol': 'broker-transport-v1',
            'publicOrigin': origin.origin,
            'scheme': 'http',
            'allowInsecureHttp': true,
            'directTls': false,
          },
        };
      } else if (path == '/api/v1/desktops') {
        body = {'desktops': <Object>[], 'features': ?features};
      } else if (refusal case (final status, final code)?) {
        // A refusal as the server writes it.
        request.response.statusCode = status;
        body = {
          'error': {'code': code},
        };
      } else if (path == '/api/v1/usage/live') {
        body = liveAnswer();
      } else if (path.startsWith('/api/v1/usage/timeline/')) {
        body = timelineAnswer(path.split('/').last);
      } else if (path.startsWith('/api/v1/usage/summary/')) {
        body = summaryAnswer(7);
      } else if (path.startsWith('/api/v1/usage/events/')) {
        body = {
          'protocol': usageProtocol,
          'more': false,
          'counts': {'logins': 1, 'connections': 0},
          'accounts': [
            {'account': 'kim', 'logins': 1, 'connections': 0},
          ],
          'events': [loginEvent('kim', at(8, 40))],
        };
      } else {
        request.response.statusCode = 404;
        body = {
          'error': {'code': 'not_found'},
        };
      }
      request.response.write(jsonEncode(body));
      await request.response.close();
    });
    api = HttpBrokerApi(origin: origin);
    addTearDown(() async {
      api.close();
      approval.release();
      await server.close(force: true);
    });
  });

  test('모니터링 is offered only to the sign-in whose list of desktops said so', () async {
    expect(api.monitoringOffered('admin-token'), isFalse);
    await api.desktops('admin-token');
    expect(api.monitoringOffered('admin-token'), isTrue);
    // Another sign-in on the same app object did not hear it.
    expect(api.monitoringOffered('other-token'), isFalse);
    // The server stops offering it (the account is a person again, or the
    // server was put back to a version before it).
    features = {'desktopOrganize': 1};
    await api.desktops('admin-token');
    expect(api.monitoringOffered('admin-token'), isFalse);
    features = null;
    await api.desktops('admin-token');
    expect(api.monitoringOffered('admin-token'), isFalse);
    // Only a whole number from one up is an offer.
    for (final odd in <Object?>[0, true, '1', 1.5, -1, null]) {
      features = {'monitoring': odd};
      await api.desktops('admin-token');
      expect(api.monitoringOffered('admin-token'), isFalse, reason: '$odd');
    }
    features = {'monitoring': 2};
    await api.desktops('admin-token');
    expect(api.monitoringOffered('admin-token'), isTrue);
  });

  test('the number the server offers it with says what it holds', () async {
    expect(api.monitoringLevel('admin-token'), 0);
    await api.desktops('admin-token');
    expect(api.monitoringLevel('admin-token'), 1);
    expect(api.monitoringLevel('other-token'), 0);
    // A server of 1.2.123 has no timeline: it is not asked for one.
    await expectLater(
      api.usageTimeline('admin-token', day: usageToday),
      throwsA(
        isA<BrokerException>()
            .having((e) => e.status, 'status', 404)
            .having((e) => UsageFailure.of(e), 'failure', UsageFailure.unsupported),
      ),
    );
    expect([for (final request in requests) request.path], ['/api/v1/desktops']);
    features = {'desktopOrganize': 1, 'monitoring': 2};
    await api.desktops('admin-token');
    expect(api.monitoringLevel('admin-token'), 2);
    requests.clear();
    final timeline = await api.usageTimeline('admin-token', day: usageToday);
    expect(timeline.lanes, hasLength(3));
    expect(requests.single.path, '/api/v1/usage/timeline/$usageToday');
    expect(requests.single.method, 'GET');
    expect(requests.single.bearer, 'Bearer admin-token');
    // What is no date is not sent at all; another sign-in heard nothing.
    requests.clear();
    for (final day in ['today', '', '2026-12-29/../live', '2026-1-1']) {
      await expectLater(
        api.usageTimeline('admin-token', day: day),
        throwsA(isA<BrokerException>().having((e) => e.code, 'code', 'invalid_usage_range')),
        reason: day,
      );
    }
    await expectLater(
      api.usageTimeline('other-token', day: usageToday),
      throwsA(isA<BrokerException>().having((e) => e.status, 'status', 404)),
    );
    expect(requests, isEmpty);
    // The offer goes: so does the level.
    features = {'desktopOrganize': 1};
    await api.desktops('admin-token');
    expect(api.monitoringLevel('admin-token'), 0);
    // A number above what this app knows is still an offer of what it knows.
    features = {'monitoring': 9};
    await api.desktops('admin-token');
    expect(api.monitoringLevel('admin-token'), 9);
    expect((await api.usageTimeline('admin-token', day: usageToday)).day, usageToday);
  });

  test('the three reads are GETs with the sign-in, on their own paths', () async {
    final live = await api.usageLive('admin-token');
    expect(live.people, 3);
    final summary = await api.usageSummary(
      'admin-token',
      from: '2026-12-23',
      to: usageToday,
    );
    expect(summary.days, hasLength(7));
    final events = await api.usageEvents(
      'admin-token',
      from: usageToday,
      to: usageToday,
    );
    expect(events.events.single.account, 'kim');
    await api.usageEvents(
      'admin-token',
      from: '2026-12-01',
      to: usageToday,
      account: 'kim lee/한?#',
      page: 3,
    );
    await api.usageEvents(
      'admin-token',
      from: usageToday,
      to: usageToday,
      account: 'kim',
    );
    expect([for (final request in requests) request.path], [
      '/api/v1/usage/live',
      '/api/v1/usage/summary/2026-12-23/$usageToday',
      '/api/v1/usage/events/$usageToday/$usageToday',
      // A login id is one part of the path, whatever is in it.
      '/api/v1/usage/events/2026-12-01/$usageToday/user/kim%20lee%2F%ED%95%9C%3F%23/page/3',
      '/api/v1/usage/events/$usageToday/$usageToday/user/kim',
    ]);
    expect(requests.every((request) => request.method == 'GET'), isTrue);
    expect(
      requests.every((request) => request.bearer == 'Bearer admin-token'),
      isTrue,
    );
  });

  test('what is no date or no page is not sent at all', () async {
    Matcher refused() => throwsA(
      isA<BrokerException>().having((e) => e.code, 'code', 'invalid_usage_range'),
    );
    await expectLater(
      api.usageEvents('t', from: '2026-12-29/../admin', to: usageToday),
      refused(),
    );
    await expectLater(
      api.usageEvents('t', from: usageToday, to: 'today'),
      refused(),
    );
    await expectLater(
      api.usageEvents('t', from: usageToday, to: usageToday, page: 0),
      refused(),
    );
    await expectLater(
      api.usageEvents('t', from: usageToday, to: usageToday, page: 501),
      refused(),
    );
    await expectLater(
      api.usageSummary('t', from: '', to: usageToday),
      refused(),
    );
    expect(requests, isEmpty);
  });

  test('the server\'s refusals arrive with their status', () async {
    for (final (status, code, failure) in [
      (403, 'administrator_required', UsageFailure.notAdministrator),
      (401, 'session_expired', UsageFailure.signedOut),
      (404, 'not_found', UsageFailure.unsupported),
      (429, 'too_many_usage_requests', UsageFailure.busy),
      (400, 'invalid_usage_range', UsageFailure.other),
    ]) {
      refusal = (status, code);
      Object? error;
      try {
        await api.usageLive('token');
      } catch (caught) {
        error = caught;
      }
      expect(error, isA<BrokerException>(), reason: '$status');
      expect((error as BrokerException).status, status);
      expect(error.code, code);
      expect(UsageFailure.of(error), failure);
    }
  });

  test('an answer that is not the protocol is refused, not shown', () async {
    refusal = (200, 'ok');
    await expectLater(
      api.usageLive('token'),
      throwsA(
        isA<BrokerException>().having((e) => e.code, 'code', 'invalid_response'),
      ),
    );
  });
}
