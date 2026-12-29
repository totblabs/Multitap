// The Windows app's own sign-in, connect and relay dial against the real broker code
// (broker.mjs), on an address without a port. Run before an app release: README.md.
import 'dart:async';
import 'dart:convert';
import 'dart:io';

import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/broker_probe.dart';
import 'package:multitap_client/data/desktop_watch.dart';
import 'package:multitap_client/data/relay_socket.dart';
import 'package:multitap_client/data/usage_monitor.dart';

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

  // app-monitoring-v1 with the app's own code against the real broker: an administrator's app is offered 모니터링 and
  // reads who is connected, the day's history and the statistics while a person has a desktop open; the person's app
  // is neither offered it nor answered.
  test('an administrator reads who is connected; a person is refused', () async {
    final origin = Uri.parse('http://127.0.0.1');
    await probeBroker(origin, httpConsentOrigin: 'http://127.0.0.1');
    final person = await _Device.start(origin, 'windows');
    final admin = HttpBrokerApi(origin: origin, clientPlatform: 'android');
    addTearDown(person.close);
    addTearDown(admin.close);
    Future<void> until(String what, Future<bool> Function() test) async {
      for (final watch = Stopwatch()..start(); !await test();) {
        if (watch.elapsed > const Duration(seconds: 8)) fail(what);
        await Future<void>.delayed(const Duration(milliseconds: 50));
      }
    }

    await person.signIn();
    final desktop = (await person.api.desktops(person.token)).single.id;
    final window = await person.open(desktop);
    expect(person.api.monitoringOffered(person.token), isFalse);
    for (final read in [
      () => person.api.usageLive(person.token),
      () => person.api.usageEvents(person.token, from: '2026-12-29', to: '2026-12-29'),
      () => person.api.usageSummary(person.token, from: '2026-12-29', to: '2026-12-29'),
    ]) {
      await expectLater(
        read(),
        throwsA(
          isA<BrokerException>()
              .having((e) => e.status, 'status', 403)
              .having((e) => e.code, 'code', 'administrator_required'),
        ),
      );
    }

    final session = await admin.login('probe-admin', 'Probe-admin-1267');
    try {
      expect(session.isAdministrator, isTrue);
      expect(admin.monitoringOffered(session.token), isFalse);
      await admin.desktops(session.token);
      expect(admin.monitoringOffered(session.token), isTrue);

      // 지금: both are signed in, the person is connected, by the apps they said they are.
      late UsageLive live;
      await until('the person\'s picture is ready', () async {
        live = await admin.usageLive(session.token);
        return live.connections.length == 1 && live.connections.single.ready;
      });
      expect(live.people, 2);
      final persons = live.persons;
      expect([for (final one in persons) one.account], ['probe', 'probe-admin']);
      final connection = persons.first.connections.single;
      expect(connection.desktopId, desktop);
      expect(connection.desktopName, 'Probe desktop');
      expect(connection.platform, UsagePlatform.windows);
      expect(connection.address, '127.0.0.1');
      expect(DateTime.now().difference(connection.since!).inSeconds.abs(), lessThan(60));
      expect(persons.first.logins.single.platform, UsagePlatform.windows);
      expect(persons.first.logins.single.desktops, ['Probe desktop']);
      expect(persons.last.logins.single.platform, UsagePlatform.android);
      expect(persons.last.connections, isEmpty);
      expect(live.todayConnections, greaterThanOrEqualTo(1));
      expect(live.todayLogins, greaterThanOrEqualTo(2));
      expect(UsageDay.valid(live.today), isTrue);

      // 내역: today's page has that connection, still running, and both sign-ins.
      final day = await admin.usageEvents(session.token, from: live.today, to: live.today);
      final running = day.events.firstWhere((event) => event.kind == UsageEventKind.connection && event.live);
      expect(running.account, 'probe');
      expect(running.desktopName, 'Probe desktop');
      expect(running.endedAt, isNull);
      expect(
        {for (final event in day.events) if (event.kind == UsageEventKind.login && event.live) event.account},
        {'probe', 'probe-admin'},
      );
      expect(day.connections, live.todayConnections);
      expect(day.logins, live.todayLogins);
      final counted = day.accounts.firstWhere((entry) => entry.account == 'probe');
      expect(counted.connections, greaterThanOrEqualTo(1));
      // One person's part, by a login id in the path.
      final mine = await admin.usageEvents(session.token, from: live.today, to: live.today, account: 'probe-admin');
      expect(mine.events, isNotEmpty);
      expect(mine.events.every((event) => event.account == 'probe-admin'), isTrue);
      expect(mine.connections, 0);
      final nobody = await admin.usageEvents(session.token, from: live.today, to: live.today, account: 'no such/one?');
      expect(nobody.events, isEmpty);

      // 통계: the day's connected time per person and per desktop.
      final week = await admin.usageSummary(session.token, from: UsageDay.shift(live.today, -6), to: live.today);
      expect(week.days, hasLength(7));
      expect(week.days.last, live.today);
      final user = week.users.firstWhere((row) => row.key == 'probe');
      expect(user.connections, greaterThanOrEqualTo(1));
      expect(user.dailyConnections.last, user.connections);
      final used = week.desktops.single;
      expect(used.key, desktop);
      expect(used.name, 'Probe desktop');
      expect(used.users.single.account, 'probe');
      expect(week.total.connections, greaterThanOrEqualTo(user.connections));

      // The picture closes: 지금 has nobody connected, and the history says when and how it ended.
      await window.close();
      await until('the connection is over', () async => (await admin.usageLive(session.token)).connections.isEmpty);
      late UsageEvent ended;
      await until('the history has its end', () async {
        final after = await admin.usageEvents(session.token, from: live.today, to: live.today, account: 'probe');
        ended = after.events.firstWhere((event) => event.kind == UsageEventKind.connection && event.startedAt == running.startedAt);
        return !ended.live && ended.endedAt != null;
      });
      expect(ended.durationMs, isNotNull);
      expect(ended.endReason, isNotNull);

      // A method other than reading is refused, and so is the administrator once signed out.
      final client = HttpClient();
      final post = await client.postUrl(origin.resolve('/api/v1/usage/live'));
      post.headers.set(HttpHeaders.authorizationHeader, 'Bearer ${session.token}');
      final answer = await post.close();
      await answer.drain<void>();
      client.close();
      expect(answer.statusCode, 405);
    } finally {
      await admin.logout(session.token);
    }
    await expectLater(
      admin.usageLive(session.token),
      throwsA(isA<BrokerException>().having((e) => e.status, 'status', 401)),
    );
  });

  // both-devices-v1, with the sign-in, the live channel and the relay dial of both apps: a PC and a phone of one account
  // side by side, a desktop that changes hands after its question, and each signed out by the other.
  test('a PC and a phone side by side, and each signs the other out', () async {
    final origin = Uri.parse('http://127.0.0.1');
    await probeBroker(origin, httpConsentOrigin: 'http://127.0.0.1');
    final pc = await _Device.start(origin, 'windows');
    final phone = await _Device.start(origin, 'android');
    addTearDown(pc.close);
    addTearDown(phone.close);
    Future<void> until(String what, bool Function() test) async {
      for (final watch = Stopwatch()..start(); !test();) {
        if (watch.elapsed > const Duration(seconds: 8)) fail(what);
        await Future<void>.delayed(const Duration(milliseconds: 10));
      }
    }

    await pc.signIn();
    await until('the PC hears that it is alone', () => pc.others.isNotEmpty);
    expect(pc.others.last, isEmpty);
    final desktop = (await pc.api.desktops(pc.token)).single.id;
    final window = await pc.open(desktop);

    // The phone signs in without a question; the PC's open desktop goes on.
    await phone.signIn();
    await until('both hear of one another', () => pc.others.last.isNotEmpty && phone.others.isNotEmpty);
    expect(pc.others.last, {OtherDevice.phone});
    expect(phone.others.last, {OtherDevice.pc});
    expect(pc.ended, isNull);
    expect(window.closeCode, isNull);
    expect((await phone.api.desktops(phone.token)).single.id, desktop);

    // One desktop is shown in one place: a question first, and then the picture moves. Both stay signed in.
    StreamTakeoverOffer? offer;
    try {
      await phone.api.connect(phone.token, desktop);
    } on BrokerException catch (error) {
      offer = error.takeoverOffer;
    }
    expect(offer, isNotNull);
    expect(window.closeCode, isNull);
    expect(await phone.api.confirmTakeover(phone.token, desktop, offer!), isTrue);
    final moved = await phone.open(desktop);
    await until('the picture at the PC has ended', () => window.closeCode != null);
    expect(pc.ended, isNull);
    expect(await pc.api.desktops(pc.token), hasLength(1));

    // The PC signs the phone out: its picture ends, and it hears why.
    expect(await pc.api.signOutOthers(pc.token), 1);
    await until('the phone hears why', () => phone.ended != null);
    expect(phone.ended, 'pc_login_replaced');
    await until('the picture at the phone has ended', () => moved.closeCode != null);
    await until('the PC hears that it is alone', () => pc.others.last.isEmpty);
    await expectLater(
      phone.api.desktops(phone.token),
      throwsA(isA<BrokerException>().having((e) => e.code, 'code', 'pc_login_replaced')),
    );
    expect(await pc.api.signOutOthers(pc.token), 0);

    // And the other way round.
    final again = await pc.open(desktop);
    await phone.signIn();
    await until('the phone hears of the PC', () => phone.others.isNotEmpty && phone.others.last.isNotEmpty);
    expect(await phone.api.signOutOthers(phone.token), 1);
    await until('the PC hears why', () => pc.ended != null);
    expect(pc.ended, 'pc_login_replaced');
    await until('the picture at the PC has ended', () => again.closeCode != null);
    expect(await phone.api.desktops(phone.token), hasLength(1));

    // Two phones are not signed in side by side: the second asks, and the PC, signed in again, stays.
    await pc.signIn();
    final second = await _Device.start(origin, 'android');
    addTearDown(second.close);
    LoginConfirmation? question;
    try {
      await second.api.loginInteractively('probe', 'Probe-desk-1267');
    } on LoginConfirmationRequired catch (required) {
      question = required.challenge;
    }
    expect(question, isNotNull);
    expect(phone.ended, isNull);
    second.adopt(await second.api.confirmLogin(question!));
    await until('the first phone hears why', () => phone.ended != null);
    expect(phone.ended, 'pc_login_replaced');
    expect(pc.ended, isNull);
    expect(await pc.api.desktops(pc.token), hasLength(1));
    expect(await second.api.desktops(second.token), hasLength(1));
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

/// One device with the app's own sign-in and live channel.
class _Device {
  _Device._(this.origin, this.api);
  final Uri origin;
  final HttpBrokerApi api;
  BrokerSession? _session;
  BrokerDesktopWatch? _watch;

  /// What it was told since its last sign-in.
  final others = <Set<OtherDevice>>[];
  String? ended;
  String get token => _session!.token;

  static Future<_Device> start(Uri origin, String platform) async => _Device._(
    origin,
    HttpBrokerApi(
      origin: origin,
      requestPcLoginReplacement: true,
      requestStreamTakeoverContext: true,
      clientPlatform: platform,
    ),
  );

  Future<void> signIn() async =>
      adopt(await api.loginInteractively('probe', 'Probe-desk-1267'));

  void adopt(BrokerSession session) {
    _watch?.close();
    _session = session;
    others.clear();
    ended = null;
    _watch = BrokerDesktopWatch(origin: origin, token: session.token)
      ..otherDevices.listen(others.add)
      ..terminalAuthentication.listen((code) => ended = code)
      ..start();
  }

  /// Its picture, once the Host has said what it is.
  Future<WebSocket> open(String desktop) async {
    final connection = await api.connect(token, desktop);
    final socket = await connectRelaySocket(connection.webSocketUrl, token);
    final told = Completer<void>();
    socket.listen((message) {
      if (message is String &&
          message.contains('stream.info') &&
          !told.isCompleted) {
        told.complete();
      }
    });
    await told.future.timeout(const Duration(seconds: 8));
    return socket;
  }

  Future<void> close() async {
    await _watch?.close();
    final session = _session;
    if (session != null) {
      try {
        await api.logout(session.token);
      } on BrokerException catch (_) {} // signed out already
    }
    api.close();
  }
}
