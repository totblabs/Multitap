// app-monitoring-v1 in the app's data layer (lib/data/usage_monitor.dart):
// what the three answers mean, and when the window's model reads them.
// The server side is server/test/usage.test.mjs.
import 'dart:async';

import 'package:fake_async/fake_async.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/usage_monitor.dart';

import 'helpers/usage_fixture.dart';

Matcher invalid() => throwsA(
  isA<BrokerException>().having((e) => e.code, 'code', 'invalid_response'),
);

UsageMonitor monitorOf(FakeUsage api, {DateTime Function()? clock}) =>
    UsageMonitor(api: api, token: 'token', clock: clock ?? usageNow);

void main() {
  group('days', () {
    test('are moved by the calendar, not by a clock', () {
      expect(UsageDay.shift('2026-12-29', -1), '2026-12-28');
      expect(UsageDay.shift('2026-12-31', 1), '2027-01-01');
      expect(UsageDay.shift('2027-03-01', -1), '2027-02-28');
      expect(UsageDay.shift('2028-03-01', -1), '2028-02-29');
      expect(UsageDay.shift('2026-12-29', -730), '2024-12-29');
      expect(UsageDay.between('2026-12-23', '2026-12-29'), 6);
      expect(UsageDay.between('2026-12-29', '2026-12-23'), -6);
      expect(UsageDay.weekday('2026-12-29'), DateTime.tuesday);
      expect(UsageDay.month('2026-12-29'), 12);
      expect(UsageDay.dayOfMonth('2026-12-29'), 29);
    });

    test('a moment belongs to the day of the server\'s zone', () {
      final late = DateTime.utc(2026, 12, 28, 15, 30);
      expect(UsageDay.of(late, 9 * 60), '2026-12-29');
      expect(UsageDay.of(late, 0), '2026-12-28');
      expect(UsageDay.of(DateTime.utc(2026, 12, 29, 3), -5 * 60), '2026-12-28');
    });

    test('only a whole date is one', () {
      expect(UsageDay.valid('2026-12-29'), isTrue);
      for (final bad in [null, '', '2026-12-9', '2026/12/29', '2026-12-29 ']) {
        expect(UsageDay.valid(bad), isFalse, reason: '$bad');
      }
    });
  });

  group('지금', () {
    test('reads who is signed in and connected, and today\'s counts', () {
      final live = UsageLive.parse(liveAnswer());
      expect(live.today, usageToday);
      expect(live.todayLogins, 7);
      expect(live.todayConnections, 5);
      expect(live.people, 3);
      expect(live.timeZone, 'Asia/Seoul');
      expect(live.logins, hasLength(4));
      expect(live.connections, hasLength(2));
      final first = live.connections.first;
      expect(first.account, 'kim');
      expect(first.desktopName, 'TESTER');
      expect(first.ready, isTrue);
      // The build number is not for people.
      expect(first.version, '1.1.109');
      expect(first.platform, UsagePlatform.windows);
      expect(live.connections.last.ready, isFalse);
      expect(live.logins.first.platform, UsagePlatform.android);
      expect(live.logins[2].desktops, ['개발 VM']);
    });

    test('lists the connected first, the longest on top, then by name', () {
      final persons = UsageLive.parse(liveAnswer()).persons;
      expect([for (final person in persons) person.account], [
        'kim',
        'admin',
        'lee',
      ]);
      // A person with a PC and a phone is one person with two sign-ins.
      expect(persons[1].logins, hasLength(2));
      expect(persons[1].connections.single.desktopName, '개발 VM');
      expect(persons[2].connections, isEmpty);
    });

    test('an account without a name stays one row of its own', () {
      final live = UsageLive.parse(
        liveAnswer(
          logins: [loginRow(null, 'windows', at(9, 0)), loginRow('kim', 'web', at(9, 5))],
          connections: [connectionRow(null, 'pve-149', 'TESTER', at(9, 1))],
        ),
      );
      expect([for (final person in live.persons) person.account], [null, 'kim']);
      expect(live.persons.last.logins.single.platform, UsagePlatform.web);
    });

    test('what the app does not understand is left out, not guessed', () {
      final answer = liveAnswer(
        logins: [
          loginRow('kim', 'toaster', 'yesterday', version: '<b>1</b>', address: 'x' * 65),
        ],
        connections: [
          {'account': 'kim', 'desktopName': 'no id'},
          connectionRow('kim', 'pve-149', 'TESTER', 'never', version: 'latest'),
        ],
      );
      final live = UsageLive.parse(answer);
      final login = live.logins.single, connection = live.connections.single;
      expect(login.platform, UsagePlatform.unknown);
      expect(login.since, isNull);
      expect(login.version, isNull);
      expect(login.address, isNull);
      expect(connection.since, isNull);
      expect(connection.version, isNull);
    });

    test('another protocol or a missing part is refused whole', () {
      expect(() => UsageLive.parse(liveAnswer()..['protocol'] = 'usage-v2'), invalid());
      expect(() => UsageLive.parse(liveAnswer()..remove('checkedAt')), invalid());
      expect(() => UsageLive.parse(liveAnswer()..['today'] = '2026-12-29'), invalid());
      expect(() => UsageLive.parse(liveAnswer()..['logins'] = 'none'), invalid());
      expect(() => UsageLive.parse(liveAnswer()..remove('connections')), invalid());
      expect(
        () => UsageLive.parse(liveAnswer()..['today'] = {'date': '12-29'}),
        invalid(),
      );
    });
  });

  group('내역', () {
    test('reads sign-ins and connections with how they ended', () async {
      final api = FakeUsage();
      final page = await api.usageEvents('t', from: usageToday, to: usageToday);
      expect(page.events, hasLength(7));
      expect(page.more, isFalse);
      expect(page.logins, 4);
      expect(page.connections, 3);
      expect([for (final entry in page.accounts) '${entry.account} ${entry.total}'], [
        'kim 3',
        'admin 2',
        'lee 2',
      ]);
      final running = page.events.first, ended = page.events[2];
      expect(running.kind, UsageEventKind.connection);
      expect(running.live, isTrue);
      expect(running.desktopName, '개발 VM');
      expect(ended.live, isFalse);
      expect(ended.endReason, 'client_stopped');
      expect(ended.durationMs, 42 * 60000);
      expect(ended.endedAt, DateTime.parse(at(11, 47)));
      expect(page.events.last.estimated, isTrue);
      expect(page.events.last.kind, UsageEventKind.login);
    });

    test('a record from before the server kept them says so', () {
      final event = UsageEvent.parse(
        loginEvent('kim', at(8, 0), source: 'audit', platform: 'none', version: null),
      )!;
      expect(event.older, isTrue);
      expect(event.platform, UsagePlatform.unknown);
      expect(UsageEvent.parse(loginEvent('kim', at(8, 0)))!.older, isFalse);
    });

    test('an event without a start or a kind is dropped', () {
      expect(UsageEvent.parse({'kind': 'login'}), isNull);
      expect(UsageEvent.parse(loginEvent('kim', at(8, 0))..['kind'] = 'visit'), isNull);
      expect(UsageEvent.parse('login'), isNull);
      // A reason that is not one of the server's words is not shown as one.
      final odd = UsageEvent.parse(
        loginEvent('kim', at(8, 0), reason: 'Robert\'); DROP'),
      )!;
      expect(odd.endReason, isNull);
      expect(
        UsageEvent.parse(loginEvent('kim', at(8, 0))..['durationMs'] = -5)!.durationMs,
        isNull,
      );
    });

    test('a search looks through the name, the address and the desktop', () {
      final event = UsageEvent.parse(
        connectionEvent('Kim', 'pve-149', 'TESTER', at(8, 45), address: '192.168.0.17'),
      )!;
      for (final query in ['', '  ', 'kim', 'KIM', '192.168', 'tester', 'pve-149']) {
        expect(event.matches(query), isTrue, reason: query);
      }
      for (final query in ['lee', '10.0', 'stream', '1.1.109']) {
        expect(event.matches(query), isFalse, reason: query);
      }
    });

    test('another protocol is refused', () {
      expect(
        () => UsageEvents.parse({'protocol': 'usage-v0', 'events': []}),
        invalid(),
      );
      expect(() => UsageEvents.parse({'protocol': usageProtocol}), invalid());
    });
  });

  group('통계', () {
    test('reads a period per person and per desktop, a value per day', () {
      final summary = UsageSummary.parse(summaryAnswer(7));
      expect(summary.days, hasLength(7));
      expect(summary.days.first, '2026-12-23');
      expect(summary.days.last, usageToday);
      expect(summary.truncated, isFalse);
      expect([for (final row in summary.users) row.name], ['kim', 'admin', 'lee']);
      final kim = summary.users.first;
      expect(kim.daily, hasLength(7));
      expect(kim.daily.last, 327 * 60000);
      expect(kim.connectedMs, (327 + 6 * 380) * 60000);
      expect(kim.daysUsed, 7);
      expect(summary.users.last.daysUsed, 2);
      final tester = summary.desktops.first;
      expect(tester.key, 'pve-149');
      expect(tester.name, 'TESTER');
      expect([for (final user in tester.users) user.account], ['kim', 'lee']);
      expect(summary.total.connectedMs, greaterThan(kim.connectedMs));
    });

    test('a short list of days is filled, a long one cut', () {
      final answer = summaryAnswer(7);
      (answer['users'] as List).first['daily'] = [60000, 'x', -1];
      final kim = UsageSummary.parse(answer).users.first;
      expect(kim.daily, [60000, 0, 0, 0, 0, 0, 0]);
      final long = summaryAnswer(2);
      (long['users'] as List).first['daily'] = [1, 2, 3, 4];
      expect(UsageSummary.parse(long).users.first.daily, [1, 2]);
    });

    test('an answer without its days or totals is refused', () {
      expect(() => UsageSummary.parse(summaryAnswer(7)..['days'] = []), invalid());
      expect(
        () => UsageSummary.parse(summaryAnswer(7)..['days'] = ['today']),
        invalid(),
      );
      expect(() => UsageSummary.parse(summaryAnswer(7)..remove('totals')), invalid());
      expect(() => UsageSummary.parse(summaryAnswer(7)..['users'] = null), invalid());
      expect(
        () => UsageSummary.parse(summaryAnswer(7)..['protocol'] = null),
        invalid(),
      );
    });
  });

  test('a failure is named by what the server said', () {
    UsageFailure of(int status) =>
        UsageFailure.of(BrokerException('whatever', status));
    expect(of(401), UsageFailure.signedOut);
    expect(of(403), UsageFailure.notAdministrator);
    expect(of(404), UsageFailure.unsupported);
    expect(of(405), UsageFailure.unsupported);
    expect(of(429), UsageFailure.busy);
    for (final status in [0, 502, 503, 504]) {
      expect(of(status), UsageFailure.unreachable);
    }
    expect(of(500), UsageFailure.other);
    expect(of(400), UsageFailure.other);
    // The server answered, with something this app cannot read: that is
    // no server out of reach.
    expect(
      UsageFailure.of(const BrokerException('invalid_response')),
      UsageFailure.other,
    );
    expect(UsageFailure.of(StateError('x')), UsageFailure.other);
  });

  group('the window\'s model', () {
    test('reads 지금 at once and every five seconds, only while seen', () {
      fakeAsync((time) {
        final api = FakeUsage();
        final monitor = monitorOf(api)..start();
        var changes = 0;
        monitor.addListener(() => changes++);
        time.flushMicrotasks();
        // Who is here now, and today's line under it.
        expect(api.calls, ['live', 'timeline $usageToday']);
        expect(monitor.live.value!.people, 3);
        expect(monitor.live.loading, isFalse);
        expect(changes, greaterThan(0));
        time.elapse(const Duration(seconds: 15));
        expect(api.count('live'), 4);
        // Nothing else is read while only 지금 is shown.
        expect(api.calls.toSet(), {'live', 'timeline $usageToday'});
        // Behind another window, or the phone put down: nothing is asked.
        monitor.active = false;
        time.elapse(const Duration(minutes: 5));
        expect(api.count('live'), 4);
        // Back: one read at once, then the beat again.
        monitor.active = true;
        time.flushMicrotasks();
        expect(api.count('live'), 5);
        monitor.dispose();
        time.elapse(const Duration(minutes: 1));
        expect(api.count('live'), 5);
      });
    });

    test('a failed read keeps what was read, and says why', () {
      fakeAsync((time) {
        final api = FakeUsage();
        final monitor = monitorOf(api)..start();
        time.flushMicrotasks();
        api.failure = const BrokerException('network_error');
        time.elapse(const Duration(seconds: 5));
        expect(monitor.live.failure, UsageFailure.unreachable);
        expect(monitor.live.value!.people, 3);
        // It goes on asking, and the failure goes with the next answer.
        api.failure = null;
        time.elapse(const Duration(seconds: 5));
        expect(monitor.live.failure, isNull);
        monitor.dispose();
      });
    });

    // A request runs up to 15 seconds into its limit, and the beat comes
    // every 5: each new read once took the place of the one on its way, so
    // neither an answer nor a failure was ever the newest. Nothing was said,
    // and a window opened then turned its wheel for good.
    test('a path that answers slower than the beat is still heard', () {
      fakeAsync((time) {
        final api = FakeUsage()
          ..liveDelay = const Duration(seconds: 12)
          ..liveFailure = const BrokerException('network_error');
        final monitor = monitorOf(api)..start();
        time.flushMicrotasks();
        expect(monitor.live.loading, isTrue);
        time.elapse(const Duration(seconds: 11));
        // The beats in between joined the read on its way.
        expect(api.count('live'), 1);
        expect(monitor.live.loading, isTrue);
        time.elapse(const Duration(seconds: 2));
        expect(monitor.live.loading, isFalse);
        expect(monitor.live.failure, UsageFailure.unreachable);
        // A server that needs 7 seconds for each answer is shown too.
        api
          ..liveFailure = null
          ..liveDelay = const Duration(seconds: 7);
        time.elapse(const Duration(seconds: 12));
        expect(monitor.live.failure, isNull);
        expect(monitor.live.value!.people, 3);
        final asked = api.count('live');
        // 새로고침 while one is on its way joins it as well.
        unawaited(monitor.refresh());
        unawaited(monitor.refresh());
        time.flushMicrotasks();
        expect(api.count('live'), lessThanOrEqualTo(asked + 1));
        monitor.dispose();
        time.elapse(const Duration(seconds: 30));
      });
    });

    for (final (status, failure) in [
      (401, UsageFailure.signedOut),
      (403, UsageFailure.notAdministrator),
      (404, UsageFailure.unsupported),
    ]) {
      test('is not asked again and again after $status', () {
        fakeAsync((time) {
          final api = FakeUsage()..failure = BrokerException('refused', status);
          final monitor = monitorOf(api)
            ..watchHistory = true
            ..start();
          time.flushMicrotasks();
          expect(monitor.live.failure, failure);
          time.elapse(const Duration(minutes: 2));
          expect(api.calls, ['live']);
          monitor.dispose();
        });
      });
    }

    for (final status in [401, 403]) {
      test('an account that may not read it any more ($status) keeps nothing', () async {
        final api = FakeUsage();
        final monitor = monitorOf(api);
        await monitor.readLive();
        await monitor.readHistory();
        await monitor.readStats();
        expect(monitor.events, isNotEmpty);
        // Whichever read hears it first.
        api.eventsFailure = BrokerException('refused', status);
        await monitor.readHistory(quiet: true);
        final failure = status == 401
            ? UsageFailure.signedOut
            : UsageFailure.notAdministrator;
        expect(monitor.live.failure, failure);
        expect(monitor.live.value, isNull);
        expect(monitor.history.value, isNull);
        expect(monitor.events, isEmpty);
        expect(monitor.dayCounts, isNull);
        expect(monitor.stats.value, isNull);
        expect(monitor.stats.failure, failure);
        monitor.dispose();
      });
    }

    test('too many requests are asked again on the next beat', () {
      fakeAsync((time) {
        final api = FakeUsage()..failure = const BrokerException('too_many', 429);
        final monitor = monitorOf(api)..start();
        time.flushMicrotasks();
        expect(monitor.live.failure, UsageFailure.busy);
        time.elapse(const Duration(seconds: 10));
        expect(api.count('live'), 3);
        monitor.dispose();
      });
    });

    test('the day\'s events come a page at a time and 더 보기 adds one', () async {
      final api = FakeUsage(pageSize: 3);
      final monitor = monitorOf(api);
      await monitor.readLive();
      await monitor.readHistory();
      expect(monitor.day, usageToday);
      expect(monitor.onToday, isTrue);
      expect(monitor.events, hasLength(3));
      expect(monitor.historyMore, isTrue);
      // The whole day's counts, not only this page's.
      expect(monitor.dayCounts!.logins, 4);
      expect(monitor.dayCounts!.connections, 3);
      await monitor.readMoreHistory();
      expect(monitor.events, hasLength(6));
      expect(monitor.historyMore, isTrue);
      await monitor.readMoreHistory();
      expect(monitor.events, hasLength(7));
      expect(monitor.historyMore, isFalse);
      await monitor.readMoreHistory();
      expect(api.count('events'), 3);
      expect(api.calls.last, 'events $usageToday $usageToday * 3');
      monitor.dispose();
    });

    test('더 보기 is given back when the day is read anew meanwhile', () async {
      final api = FakeUsage(pageSize: 3);
      final monitor = monitorOf(api)..watchHistory = true;
      await monitor.readLive();
      await monitor.readHistory();
      // The page is on its way when 새로고침 is pressed.
      api.eventsGate = Completer<void>();
      final page = monitor.readMoreHistory();
      expect(monitor.historyReadingMore, isTrue);
      final again = monitor.refresh();
      api.eventsGate!.complete();
      api.eventsGate = null;
      await Future.wait([page, again]);
      expect(monitor.historyReadingMore, isFalse);
      // The day as it was read anew, and the button works.
      expect(monitor.events, hasLength(3));
      expect(monitor.historyMore, isTrue);
      await monitor.readMoreHistory();
      expect(monitor.events, hasLength(6));
      monitor.dispose();
    });

    test('a search reads the chosen day to its end', () async {
      final api = FakeUsage(pageSize: 3);
      final monitor = monitorOf(api);
      await monitor.readLive();
      await monitor.readHistory();
      expect(monitor.events, hasLength(3));
      expect(monitor.readingWholeDay, isFalse);
      monitor.wholeDay = true;
      expect(monitor.readingWholeDay, isTrue);
      await pumpEventQueue();
      expect(monitor.events, hasLength(7));
      expect(monitor.historyMore, isFalse);
      expect(monitor.readingWholeDay, isFalse);
      expect(api.count('events'), 3);
      // Another day while the search is on: that one is read whole too.
      api.days['2026-12-28'] = [
        for (var i = 0; i < 5; i++) loginEvent('kim', at(9, i, day: 28)),
      ];
      monitor.chooseDay('2026-12-28');
      await pumpEventQueue();
      expect(monitor.events, hasLength(5));
      // A failure stops it; the next read of the day goes on from there.
      api.days['2026-12-27'] = [
        for (var i = 0; i < 7; i++) loginEvent('kim', at(9, i, day: 27)),
      ];
      monitor.chooseDay('2026-12-27');
      api.eventsFailure = const BrokerException('network_error');
      await pumpEventQueue();
      expect(monitor.history.failure, UsageFailure.unreachable);
      expect(monitor.readingWholeDay, isFalse);
      final asked = api.count('events');
      await pumpEventQueue();
      expect(api.count('events'), asked);
      api.eventsFailure = null;
      await monitor.readHistory();
      await pumpEventQueue();
      expect(monitor.events, hasLength(7));
      // Without a search only what was asked for is read.
      monitor.wholeDay = false;
      monitor.chooseDay(null);
      await pumpEventQueue();
      expect(monitor.events, hasLength(3));
      monitor.dispose();
    });

    test('a row that moved on to the next page is shown once', () async {
      final api = FakeUsage(pageSize: 3);
      final monitor = monitorOf(api);
      await monitor.readLive();
      await monitor.readHistory();
      final third = monitor.events[2];
      // Somebody signs in before the next page is asked for: every row
      // moves down by one, and the next page begins with the third again.
      api.days[usageToday]!.insert(0, loginEvent('park', at(13, 31), live: true));
      await monitor.readMoreHistory();
      expect(monitor.events, hasLength(5));
      expect(
        monitor.events.where(
          (event) =>
              event.startedAt == third.startedAt && event.account == third.account,
        ),
        hasLength(1),
      );
      monitor.dispose();
    });

    test('the timer\'s read keeps to the 50 pages too', () async {
      final api = FakeUsage(
        days: {
          usageToday: [
            for (var i = 0; i < 60; i++)
              loginEvent('kim', at(10, i)),
          ],
        },
        pageSize: 1,
      );
      final monitor = monitorOf(api)..watchHistory = true;
      await monitor.readLive();
      await monitor.readHistory();
      for (var i = 0; i < 60 && monitor.historyMore; i++) {
        await monitor.readMoreHistory();
      }
      expect(monitor.history.value, hasLength(50));
      expect(monitor.historyMore, isFalse);
      // The list ends before the day does, and that is known.
      expect(monitor.historyCapped, isTrue);
      await monitor.readHistory(quiet: true);
      expect(monitor.history.value, hasLength(50));
      expect(monitor.historyMore, isFalse);
      expect(monitor.historyCapped, isTrue);
      // Another day that ends within the pages: nothing is cut there.
      monitor.chooseDay('2026-12-28');
      await pumpEventQueue();
      expect(monitor.history.value, hasLength(1));
      expect(monitor.historyCapped, isFalse);
      monitor.dispose();
    });

    test('today\'s list follows the day without losing its length', () {
      fakeAsync((time) {
        final api = FakeUsage(pageSize: 3);
        final monitor = monitorOf(api, clock: () => usageNow().add(time.elapsed))
          ..watchHistory = true
          ..start();
        time.flushMicrotasks();
        unawaited(monitor.readHistory());
        time.flushMicrotasks();
        unawaited(monitor.readMoreHistory());
        time.flushMicrotasks();
        expect(monitor.events, hasLength(6));
        final before = api.count('events');
        // A new sign-in on the server.
        api.days[usageToday]!.insert(0, loginEvent('park', at(13, 31), live: true));
        var loading = false;
        monitor.addListener(() => loading |= monitor.history.loading);
        time.elapse(const Duration(seconds: 31));
        // Both pages were read again, quietly: no spinner in between.
        expect(api.count('events'), before + 2);
        expect(loading, isFalse);
        expect(monitor.events, hasLength(6));
        expect(monitor.events.first.account, 'park');
        expect(monitor.dayCounts!.logins, 5);
        monitor.dispose();
      });
    });

    test('another day is not read again on the beat', () {
      fakeAsync((time) {
        final api = FakeUsage(
          days: {usageToday: todayEvents(), '2026-12-28': [loginEvent('kim', at(9, 0, day: 28))]},
        );
        final monitor = monitorOf(api, clock: () => usageNow().add(time.elapsed))
          ..watchHistory = true
          ..start();
        time.flushMicrotasks();
        monitor.chooseDay('2026-12-28');
        time.flushMicrotasks();
        expect(monitor.onToday, isFalse);
        expect(monitor.events.single.account, 'kim');
        final before = api.count('events');
        time.elapse(const Duration(minutes: 3));
        expect(api.count('events'), before);
        monitor.dispose();
      });
    });

    test('one person\'s part keeps everyone\'s counts beside it', () async {
      final api = FakeUsage();
      final monitor = monitorOf(api);
      await monitor.readLive();
      await monitor.readHistory();
      monitor.chooseWho('kim');
      await pumpEventQueue();
      expect(monitor.who, 'kim');
      expect([for (final event in monitor.events) event.account], ['kim', 'kim', 'kim']);
      expect(monitor.dayCounts!.accounts, hasLength(3));
      expect(api.calls.last, 'events $usageToday $usageToday kim 1');
      // Chosen first on a day not read yet: everyone's counts are read too.
      final fresh = monitorOf(api);
      await fresh.readLive();
      fresh.chooseWho('lee');
      await pumpEventQueue();
      expect(fresh.events, hasLength(2));
      expect(fresh.dayCounts!.accounts, hasLength(3));
      monitor.dispose();
      fresh.dispose();
    });

    test('a day is kept between the oldest record and today', () async {
      final api = FakeUsage();
      final monitor = monitorOf(api);
      await monitor.readLive();
      expect(monitor.firstDay, '2024-12-29');
      monitor.chooseDay('2030-01-01');
      expect(monitor.day, usageToday);
      monitor.chooseDay('2020-01-01');
      expect(monitor.day, '2024-12-29');
      await pumpEventQueue();
      monitor.chooseWho('kim');
      await pumpEventQueue();
      // Another day starts from everyone again.
      monitor.chooseDay('2026-12-28');
      expect(monitor.who, isNull);
      expect(monitor.dayCounts, isNull);
      monitor.chooseDay(null);
      expect(monitor.onToday, isTrue);
      await pumpEventQueue();
      monitor.dispose();
    });

    test('a late answer for a day left behind is dropped', () async {
      final api = FakeUsage(
        days: {usageToday: todayEvents(), '2026-12-28': [loginEvent('kim', at(9, 0, day: 28))]},
      );
      final monitor = monitorOf(api);
      await monitor.readLive();
      final gate = api.eventsGate = Completer<void>();
      monitor.chooseDay('2026-12-28');
      await pumpEventQueue();
      api.eventsGate = null;
      monitor.chooseDay(null);
      await pumpEventQueue();
      expect(monitor.events, hasLength(7));
      gate.complete();
      await pumpEventQueue();
      expect(monitor.day, usageToday);
      expect(monitor.events, hasLength(7));
      monitor.dispose();
    });

    test('midnight on the server moves "today" on', () {
      fakeAsync((time) {
        var today = usageToday;
        final api = FakeUsage(
          days: {usageToday: todayEvents(), '2026-12-30': <Map<String, dynamic>>[]},
        )..live = () => liveAnswer(today: today);
        final monitor = monitorOf(api)
          ..watchHistory = true
          ..start();
        time.flushMicrotasks();
        unawaited(monitor.readHistory());
        time.flushMicrotasks();
        expect(monitor.events, hasLength(7));
        today = '2026-12-30';
        time.elapse(const Duration(seconds: 5));
        expect(monitor.day, '2026-12-30');
        expect(monitor.events, isEmpty);
        expect(monitor.history.value, isNotNull);
        monitor.dispose();
      });
    });

    test('the statistics cover the chosen period up to today', () async {
      final api = FakeUsage();
      final monitor = monitorOf(api);
      await monitor.readLive();
      expect(monitor.range, UsageRange.week);
      expect(monitor.span, ('2026-12-23', usageToday));
      await monitor.readStats();
      expect(monitor.stats.value!.days, hasLength(7));
      monitor.chooseRange(UsageRange.month);
      expect(monitor.stats.value, isNull);
      await pumpEventQueue();
      expect(monitor.span, ('2026-11-30', usageToday));
      expect(monitor.stats.value!.days, hasLength(30));
      monitor.chooseRange(UsageRange.today);
      await pumpEventQueue();
      expect(monitor.span, (usageToday, usageToday));
      // Each with the period of the same length before it.
      expect(api.calls.where((call) => call.startsWith('summary')), [
        'summary 2026-12-16 2026-12-22',
        'summary 2026-12-23 $usageToday',
        'summary 2026-10-31 2026-11-29',
        'summary 2026-11-30 $usageToday',
        'summary 2026-12-28 2026-12-28',
        'summary $usageToday $usageToday',
      ]);
      // The same period again asks nothing.
      monitor.chooseRange(UsageRange.today);
      await pumpEventQueue();
      expect(api.count('summary'), 6);
      monitor.dispose();
    });

    test('the statistics are read again once a minute while shown', () {
      fakeAsync((time) {
        final api = FakeUsage();
        final monitor = monitorOf(api, clock: () => usageNow().add(time.elapsed))
          ..watchStats = true
          ..start();
        time.flushMicrotasks();
        unawaited(monitor.readStats());
        time.flushMicrotasks();
        // The period, and once the period before it.
        expect(api.count('summary'), 2);
        time.elapse(const Duration(seconds: 50));
        expect(api.count('summary'), 2);
        time.elapse(const Duration(seconds: 15));
        expect(api.count('summary'), 3);
        monitor.watchStats = false;
        time.elapse(const Duration(minutes: 5));
        expect(api.count('summary'), 3);
        monitor.dispose();
      });
    });

    test('새로고침 reads what is shown, and only that', () async {
      final api = FakeUsage();
      final monitor = monitorOf(api);
      await monitor.refresh();
      expect(api.calls, ['live', 'timeline $usageToday']);
      monitor
        ..watchNow = false
        ..watchHistory = true;
      await monitor.readHistory();
      api.calls.clear();
      await monitor.refresh();
      expect(api.calls, ['live', 'events $usageToday $usageToday * 1']);
      monitor
        ..watchHistory = false
        ..watchStats = true;
      api.calls.clear();
      await monitor.refresh();
      expect(api.calls, [
        'live',
        'summary 2026-12-16 2026-12-22',
        'summary 2026-12-23 $usageToday',
      ]);
      // The timeline of 내역 with it, where that is what is shown.
      monitor
        ..watchStats = false
        ..watchTimeline = true;
      api.calls.clear();
      await monitor.refresh();
      expect(api.calls, ['live', 'timeline $usageToday']);
      monitor.dispose();
    });

    test('nothing is said or kept once the window is closed', () async {
      final api = FakeUsage();
      final monitor = monitorOf(api);
      await monitor.readLive();
      final gate = api.eventsGate = Completer<void>();
      final read = monitor.readHistory();
      var changes = 0;
      monitor.addListener(() => changes++);
      monitor.dispose();
      gate.complete();
      await read;
      expect(changes, 0);
      expect(monitor.history.value, isNull);
      await monitor.readLive();
      await monitor.readStats();
      expect(api.count('live'), 1);
      expect(api.count('summary'), 0);
    });

    test('before the server said its day, this device\'s day is used', () {
      final monitor = monitorOf(FakeUsage(), clock: () => DateTime(2027, 1, 2, 0, 5));
      expect(monitor.today, '2027-01-02');
      expect(monitor.span, ('2026-12-27', '2027-01-02'));
      monitor.dispose();
    });
  });

  group('what a server of 1.2.124 adds', () {
    DateTime clock(int hour, int minute, {int day = 29, int second = 0}) =>
        DateTime.parse(at(hour, minute, day: day, second: second));

    test('a day\'s timeline: a line per person, the longest connected on top', () {
      final timeline = UsageTimeline.parse(timelineAnswer(usageToday));
      expect(timeline.day, usageToday);
      expect(timeline.until, clock(13, 30, second: 7));
      expect(timeline.spans, hasLength(7));
      final lanes = timeline.lanes;
      expect([for (final lane in lanes) lane.account], ['kim', 'admin', 'lee']);
      // kim: 08:45 until now and 11:05 to 11:47.
      expect(lanes[0].connections, hasLength(2));
      expect(lanes[0].logins, hasLength(1));
      expect(
        lanes[0].connectedMs,
        const Duration(hours: 4, minutes: 45, seconds: 7).inMilliseconds +
            const Duration(minutes: 42).inMilliseconds,
      );
      expect(lanes[1].connectedMs, const Duration(minutes: 1, seconds: 7).inMilliseconds);
      // Only signed in: a line without a bar.
      expect(lanes[2].connections, isEmpty);
      expect(lanes[2].logins, hasLength(2));
      expect(lanes[2].connectedMs, 0);
      expect(timeline.atOnce, [
        (clock(0, 0), 0),
        (clock(8, 45), 1),
        (clock(11, 5), 2),
        (clock(11, 47), 1),
        (clock(13, 29), 2),
      ]);
      expect(timeline.most, (2, clock(11, 5)));
      // A row of the list and a bar of the timeline share their words.
      final event = timeline.spans
          .firstWhere((span) => span.desktopId == 'pve-151')
          .event;
      expect(event.durationMs, const Duration(minutes: 42).inMilliseconds);
      expect(event.endReason, 'client_stopped');
    });

    test('a day\'s timeline: only what lies inside the day, and nothing past now', () {
      final answer = timelineAnswer(
        usageToday,
        events: [
          // Began yesterday, ended today at 01:20.
          connectionEvent('kim', 'pve-149', 'TESTER', at(22, 10, day: 28), ended: at(1, 20)),
          // Ends at the moment the next begins: the two were never together.
          connectionEvent('kim', 'pve-149', 'TESTER', at(9, 0), ended: at(10, 0)),
          connectionEvent('lee', 'pve-150', '개발 VM', at(10, 0), ended: at(10, 30)),
          // Over before the day began, and one whose clock is ahead of now.
          connectionEvent('old', 'pve-149', 'TESTER', at(20, 0, day: 28), ended: at(21, 0, day: 28)),
          connectionEvent('ahead', 'pve-149', 'TESTER', at(14, 0), live: true),
        ],
      );
      final timeline = UsageTimeline.parse(answer);
      expect([for (final lane in timeline.lanes) lane.account], ['kim', 'lee']);
      expect(timeline.lanes.first.connectedMs, const Duration(hours: 2, minutes: 20).inMilliseconds);
      expect(timeline.most.$1, 1);
      expect(timeline.atOnce, [
        (clock(0, 0), 1),
        (clock(1, 20), 0),
        (clock(9, 0), 1),
        (clock(10, 30), 0),
      ]);
      // A day that is over runs to its end, whenever it is looked at.
      final past = UsageTimeline.parse(
        timelineAnswer(
          '2026-12-28',
          events: [connectionEvent('kim', 'pve-149', 'TESTER', at(22, 10, day: 28), live: true)],
        ),
      );
      expect(past.until, clock(0, 0));
      expect(past.lanes.single.connectedMs, const Duration(hours: 1, minutes: 50).inMilliseconds);
    });

    test('a timeline that is not one is refused; a span without its ends is left out', () {
      final answer = timelineAnswer(usageToday);
      answer['spans'] = <Object?>[
        ...answer['spans'] as List,
        {'kind': 'connection', 'account': 'x', 'startedAt': at(9, 0), 'endedAt': null, 'live': false},
        {'kind': 'party', 'account': 'x', 'startedAt': at(9, 0), 'endedAt': at(9, 5), 'live': false},
        {'kind': 'login', 'account': 'x', 'startedAt': 'yesterday', 'live': true},
        'x',
        null,
      ];
      expect(UsageTimeline.parse(answer).spans, hasLength(7));
      for (final bad in <Map<String, dynamic>>[
        {...timelineAnswer(usageToday), 'day': 'today'},
        {...timelineAnswer(usageToday), 'spans': 'none'},
        {...timelineAnswer(usageToday), 'now': null},
        {...timelineAnswer(usageToday), 'end': timelineAnswer(usageToday)['start']},
        {...timelineAnswer(usageToday), 'end': at(0, 0, day: 31)},
        {...timelineAnswer(usageToday), 'protocol': 'usage-v9'},
      ]) {
        expect(
          () => UsageTimeline.parse(bad),
          throwsA(isA<BrokerException>().having((e) => e.code, 'code', 'invalid_response')),
          reason: '$bad',
        );
      }
    });

    test('a connection says its picture; what is no size or no rate is left out', () {
      final live = UsageLive.parse(liveAnswer());
      final kim = live.connections.firstWhere((c) => c.account == 'kim');
      expect([for (final screen in kim.screens) (screen.width, screen.height)], [(2560, 1440)]);
      expect(kim.fps, closeTo(59.9, .01));
      expect(kim.kbps, 8400);
      final admin = live.connections.firstWhere((c) => c.account == 'admin');
      expect(admin.screens, isEmpty);
      expect(admin.fps, isNull);
      expect(admin.kbps, isNull);
      final odd = UsageLive.parse(
        liveAnswer(
          connections: [
            connectionRow('kim', 'pve-149', 'TESTER', at(8, 45))
              ..['screens'] = [
                {'width': 0, 'height': 1080},
                {'width': 1920, 'height': 1080},
                {'width': '1920', 'height': 1080},
                {'width': 99999, 'height': 1080},
                'x',
              ]
              ..['fps'] = -1
              ..['kbps'] = 'fast',
          ],
        ),
      ).connections.single;
      expect([for (final screen in odd.screens) (screen.width, screen.height)], [(1920, 1080)]);
      expect(odd.fps, isNull);
      expect(odd.kbps, isNull);
      // A server before 1.2.124 says nothing of it.
      final before = UsageLive.parse(
        liveAnswer(
          connections: [
            connectionRow('kim', 'pve-149', 'TESTER', at(8, 45))
              ..remove('screens')
              ..remove('fps')
              ..remove('kbps'),
          ],
        ),
      ).connections.single;
      expect(before.screens, isEmpty);
      expect(before.fps, isNull);
    });

    test('the statistics say the hours of the week, the most at once and the apps', () {
      final summary = UsageSummary.parse(summaryAnswer(7));
      expect(summary.weekHours, hasLength(168));
      expect(
        summary.weekHours!.fold<int>(0, (a, b) => a + b),
        summary.total.connectedMs,
      );
      expect(summary.peak, 3);
      expect(summary.peakAt, DateTime.parse(at(11, 20)));
      expect(summary.dailyPeak, [2, 2, 2, 2, 2, 2, 3]);
      expect(summary.people, 3);
      expect(summary.platforms[UsagePlatform.android]!.connections, 2);
      expect(summary.platforms[UsagePlatform.windows]!.connectedMs, greaterThan(0));
      // The first hour that holds the most: every day begins at nine.
      final (weekday, hour, ms) = summary.busiest!;
      expect(hour, 9);
      expect(ms, summary.weekHours![weekday * 24 + 9]);
      // What is not what it should be is not there; nothing else is lost.
      final odd = UsageSummary.parse(
        summaryAnswer(7)
          ..['weekHours'] = [1, 2, 3]
          ..['peak'] = {'count': -1, 'at': 'then'}
          ..['dailyPeak'] = [1, 2]
          ..['platforms'] = 'all',
      );
      expect(odd.weekHours, isNull);
      expect(odd.busiest, isNull);
      expect(odd.peak, isNull);
      expect(odd.peakAt, isNull);
      expect(odd.dailyPeak, isNull);
      expect(odd.platforms, isEmpty);
      expect(odd.total.connectedMs, summary.total.connectedMs);
      // Nobody connected: no busiest hour.
      final none = UsageSummary.parse(
        summaryAnswer(7)..['weekHours'] = List<int>.filled(168, 0),
      );
      expect(none.busiest, isNull);
    });

    test('today\'s line under 지금 is read every half minute, and only while 지금 is shown', () {
      fakeAsync((time) {
        final api = FakeUsage();
        final monitor = monitorOf(api, clock: () => usageNow().add(time.elapsed))
          ..start();
        time.flushMicrotasks();
        expect(monitor.rich, isTrue);
        expect(api.count('timeline $usageToday'), 1);
        expect(monitor.pulse.value!.most.$1, 2);
        time.elapse(const Duration(seconds: 25));
        expect(api.count('timeline'), 1);
        time.elapse(const Duration(seconds: 10));
        expect(api.count('timeline'), 2);
        monitor.watchNow = false;
        time.elapse(const Duration(minutes: 3));
        expect(api.count('timeline'), 2);
        monitor.dispose();
      });
    });

    test('today\'s line asked for while one is on its way: that one is shown, and one more follows', () {
      fakeAsync((time) {
        final api = FakeUsage();
        final monitor = monitorOf(api, clock: () => usageNow().add(time.elapsed));
        final gate = api.timelineGate = Completer<void>();
        unawaited(monitor.readPulse());
        time.flushMicrotasks();
        expect(api.count('timeline'), 1);
        // Somebody came and went meanwhile: asked for twice more. Nothing
        // goes out beside the one on its way, and that one is not dropped.
        unawaited(monitor.readPulse());
        unawaited(monitor.readPulse());
        time.flushMicrotasks();
        expect(api.count('timeline'), 1);
        expect(monitor.pulse.value, isNull);
        api.timelineGate = null;
        gate.complete();
        time.flushMicrotasks();
        expect(monitor.pulse.value, isNotNull);
        // One more for what changed while it was out: one, not two.
        expect(api.count('timeline'), 2);
        time.elapse(const Duration(seconds: 1));
        expect(api.count('timeline'), 2);
        // Nothing is on its way now: the next one goes out at once.
        unawaited(monitor.readPulse());
        time.flushMicrotasks();
        expect(api.count('timeline'), 3);
        monitor.dispose();
      });
    });

    test('a server before it is asked for nothing it does not have', () {
      fakeAsync((time) {
        final api = FakeUsage()..level = 1;
        final monitor = monitorOf(api, clock: () => usageNow().add(time.elapsed))
          ..watchTimeline = true
          ..watchHistory = true
          ..start();
        time.flushMicrotasks();
        expect(monitor.level, 1);
        expect(monitor.rich, isFalse);
        unawaited(monitor.readTimeline());
        unawaited(monitor.readPulse());
        unawaited(monitor.refresh());
        time.elapse(const Duration(minutes: 2));
        expect(api.count('timeline'), 0);
        expect(monitor.pulse.value, isNull);
        expect(monitor.timeline.value, isNull);
        expect(monitor.timeline.loading, isFalse);
        // What it has is read as before.
        expect(api.count('live'), greaterThan(20));
        expect(monitor.live.value!.connections.first.screens, isEmpty);
        monitor.dispose();
      });
    });

    test('the timeline follows the chosen day; only today is read again by itself', () {
      fakeAsync((time) {
        final api = FakeUsage(
          days: {
            usageToday: todayEvents(),
            '2026-12-28': [
              connectionEvent('kim', 'pve-149', 'TESTER', at(22, 10, day: 28), ended: at(23, 0, day: 28)),
            ],
          },
        );
        final monitor = monitorOf(api, clock: () => usageNow().add(time.elapsed))
          ..watchNow = false
          ..watchHistory = true
          ..watchTimeline = true
          ..start();
        // The window asks when the timeline is chosen.
        unawaited(monitor.readTimeline());
        time.flushMicrotasks();
        expect(api.count('timeline $usageToday'), 1);
        expect(monitor.timeline.value!.lanes, hasLength(3));
        time.elapse(const Duration(seconds: 31));
        expect(api.count('timeline $usageToday'), 2);
        monitor.chooseDay('2026-12-28');
        expect(monitor.timeline.value, isNull);
        time.flushMicrotasks();
        expect(api.count('timeline 2026-12-28'), 1);
        expect(monitor.timeline.value!.lanes.single.account, 'kim');
        // A day that is over does not change.
        time.elapse(const Duration(minutes: 3));
        expect(api.count('timeline 2026-12-28'), 1);
        // A failure keeps what was read.
        api.timelineFailure = const BrokerException('network_error');
        unawaited(monitor.readTimeline(quiet: true));
        time.flushMicrotasks();
        expect(monitor.timeline.failure, UsageFailure.unreachable);
        expect(monitor.timeline.value!.lanes.single.account, 'kim');
        monitor.dispose();
      });
    });

    test('a timeline that comes after another day was chosen is not shown under that day', () {
      fakeAsync((time) {
        final api = FakeUsage(
          days: {
            usageToday: todayEvents(),
            '2026-12-28': [
              connectionEvent('kim', 'pve-149', 'TESTER', at(22, 10, day: 28), ended: at(23, 0, day: 28)),
            ],
          },
        );
        final monitor = monitorOf(api, clock: () => usageNow().add(time.elapsed))
          ..watchNow = false
          ..watchHistory = true
          ..start();
        time.flushMicrotasks();
        // Today's timeline is on its way when the list is shown again and
        // the day before is chosen there.
        final gate = api.timelineGate = Completer<void>();
        monitor.watchTimeline = true;
        unawaited(monitor.readTimeline());
        time.flushMicrotasks();
        monitor.watchTimeline = false;
        monitor.chooseDay('2026-12-28');
        api.timelineGate = null;
        gate.complete();
        time.flushMicrotasks();
        expect(monitor.day, '2026-12-28');
        expect(monitor.timeline.value, isNull);
        expect(monitor.timeline.loading, isFalse);
        expect(monitor.timeline.failure, isNull);
        // Shown as a timeline again, the chosen day is what is read.
        monitor.watchTimeline = true;
        unawaited(monitor.readTimeline());
        time.flushMicrotasks();
        expect(api.count('timeline 2026-12-28'), 1);
        expect(monitor.timeline.value!.day, '2026-12-28');
        expect(monitor.timeline.value!.lanes.single.account, 'kim');
        // The same for an answer that fails late.
        final late = api.timelineGate = Completer<void>();
        unawaited(monitor.readTimeline(quiet: true));
        time.flushMicrotasks();
        monitor.watchTimeline = false;
        monitor.chooseDay(null);
        api.timelineGate = null;
        api.timelineFailure = const BrokerException('network_error');
        late.complete();
        time.flushMicrotasks();
        expect(monitor.timeline.value, isNull);
        expect(monitor.timeline.failure, isNull);
        monitor.dispose();
      });
    });

    test('the period before is read once for a period, and its failure takes nothing away', () {
      fakeAsync((time) {
        final api = FakeUsage();
        final monitor = monitorOf(api, clock: () => usageNow().add(time.elapsed))
          ..watchNow = false
          ..watchStats = true
          ..start();
        time.flushMicrotasks();
        unawaited(monitor.readStats());
        time.flushMicrotasks();
        expect(api.calls.where((call) => call.startsWith('summary')), [
          'summary 2026-12-16 2026-12-22',
          'summary 2026-12-23 $usageToday',
        ]);
        expect(monitor.statsBefore!.days, hasLength(7));
        time.elapse(const Duration(minutes: 3));
        // The period itself again and again; the days before it once.
        expect(api.count('summary 2026-12-16'), 1);
        expect(api.count('summary 2026-12-23'), greaterThan(2));
        monitor.dispose();
      });
      fakeAsync((time) {
        final api = FakeUsage()
          ..earlier = (days) =>
              throw const BrokerException('server_restarting', 503);
        final monitor = monitorOf(api)..watchStats = true;
        unawaited(monitor.readStats());
        time.flushMicrotasks();
        expect(monitor.stats.value!.days, hasLength(7));
        expect(monitor.stats.failure, isNull);
        expect(monitor.statsBefore, isNull);
        // It is asked again with the next read.
        api.earlier = earlierAnswer;
        unawaited(monitor.readStats(quiet: true));
        time.flushMicrotasks();
        expect(monitor.statsBefore, isNotNull);
        monitor.dispose();
      });
    });

    test('the twelve weeks of a person are whole weeks, read once in five minutes', () {
      fakeAsync((time) {
        final api = FakeUsage();
        final monitor = monitorOf(api, clock: () => usageNow().add(time.elapsed));
        // 2026-12-29 is a Tuesday: eleven weeks back from its Monday.
        expect(monitor.calendarSpan, ('2026-10-12', usageToday));
        expect(UsageDay.weekday(monitor.calendarSpan.$1), DateTime.monday);
        unawaited(monitor.readCalendar());
        time.flushMicrotasks();
        expect(api.calls, ['summary 2026-10-12 $usageToday']);
        expect(monitor.calendar.value!.days, hasLength(79));
        unawaited(monitor.readCalendar());
        time.elapse(const Duration(minutes: 4));
        unawaited(monitor.readCalendar());
        time.flushMicrotasks();
        expect(api.count('summary'), 1);
        time.elapse(const Duration(minutes: 2));
        unawaited(monitor.readCalendar());
        time.flushMicrotasks();
        expect(api.count('summary'), 2);
        monitor.dispose();
      });
    });

    test('an account that may no longer read keeps nothing of the new reads either', () async {
      final api = FakeUsage();
      final monitor = monitorOf(api)
        ..watchStats = true
        ..watchTimeline = true;
      await monitor.refresh();
      await monitor.readCalendar();
      expect(monitor.pulse.value, isNotNull);
      expect(monitor.timeline.value, isNotNull);
      expect(monitor.calendar.value, isNotNull);
      expect(monitor.statsBefore, isNotNull);
      api.failure = const BrokerException('administrator_required', 403);
      await monitor.readPulse();
      expect(monitor.pulse.value, isNull);
      expect(monitor.timeline.value, isNull);
      expect(monitor.calendar.value, isNull);
      expect(monitor.statsBefore, isNull);
      expect(monitor.live.value, isNull);
      expect(monitor.live.failure, UsageFailure.notAdministrator);
      monitor.dispose();
    });
  });
}
