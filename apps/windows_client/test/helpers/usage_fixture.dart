// app-monitoring-v1 for tests: answers in the server's own shape
// (server/src/usage.mjs), read through the app's own parsers.
import 'dart:async';

import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/usage_monitor.dart';

import '../android/android_launcher_test.dart' show FakeBroker, vm;

/// The server's day of these answers, and the moment the tests look at them
/// (this device's clock, so the texts are the same in every time zone).
const usageToday = '2026-12-29';
DateTime usageNow() => DateTime(2026, 12, 29, 13, 30);

/// A time of [usageToday] on this device's clock, as the server writes it.
String at(int hour, int minute, {int day = 29, int second = 0}) =>
    DateTime(2026, 12, day, hour, minute, second).toUtc().toIso8601String();

Map<String, dynamic> _zone() => {
  'protocol': usageProtocol,
  'timeZone': 'Asia/Seoul',
  'utcOffsetMinutes': usageNow().timeZoneOffset.inMinutes,
};

Map<String, dynamic> loginRow(
  String? account,
  String platform,
  String since, {
  String? version,
  String? address,
  List<String> desktops = const [],
}) => {
  'account': account,
  'since': since,
  'platform': platform,
  'version': version,
  'address': address,
  'connections': desktops.length,
  'desktops': desktops,
};

Map<String, dynamic> connectionRow(
  String? account,
  String id,
  String name,
  String since, {
  bool ready = true,
  String platform = 'windows',
  String? version = '1.1.109+370',
  String? address,
  List<List<int>> screens = const [],
  double? fps,
  int? kbps,
}) => {
  'sessionId': 'session-$id',
  'account': account,
  'desktopId': id,
  'desktopName': name,
  'mode': 'stream',
  'since': since,
  'ready': ready,
  'platform': platform,
  'version': version,
  'address': address,
  'activeMs': null,
  // As of server 1.2.124: the picture's size, and its rate while the Host
  // keeps saying it.
  'screens': [
    for (final screen in screens) {'width': screen[0], 'height': screen[1]},
  ],
  'fps': fps,
  'kbps': kbps,
};

/// 지금: admin on a PC and a phone, kim connected since the morning, lee only
/// signed in on a phone, and one account the server no longer has a name for.
Map<String, dynamic> liveAnswer({
  String today = usageToday,
  String? checkedAt,
  List<Map<String, dynamic>>? logins,
  List<Map<String, dynamic>>? connections,
  int todayLogins = 7,
  int todayConnections = 5,
}) {
  final signedIn =
      logins ??
      [
        loginRow('lee', 'android', at(13, 10), version: '1.1.73', address: '10.0.0.31'),
        loginRow('admin', 'android', at(12, 50), version: '1.1.73', address: '10.0.0.21'),
        loginRow(
          'admin',
          'windows',
          at(9, 0),
          version: '1.1.109+370',
          address: '10.0.0.5',
          desktops: ['개발 VM'],
        ),
        loginRow(
          'kim',
          'windows',
          at(8, 40),
          version: '1.1.108+369',
          address: '192.168.0.17',
          desktops: ['TESTER'],
        ),
      ];
  return {
    ..._zone(),
    'checkedAt': checkedAt ?? at(13, 30, second: 7),
    'today': {
      'date': today,
      'logins': todayLogins,
      'connections': todayConnections,
    },
    'totals': {'logins': 4120, 'connections': 3987},
    'recordingSince': at(0, 0, day: 1),
    'retentionDays': 730,
    'people': {for (final row in signedIn) row['account']}.length,
    'logins': signedIn,
    'connections':
        connections ??
        [
          connectionRow(
            'kim',
            'pve-149',
            'TESTER',
            at(8, 45),
            address: '192.168.0.17',
            screens: [
              [2560, 1440],
            ],
            fps: 59.9,
            kbps: 8400,
          ),
          connectionRow(
            'admin',
            'pve-150',
            '개발 VM',
            at(13, 29),
            ready: false,
            address: '10.0.0.5',
          ),
        ],
  };
}

Map<String, dynamic> loginEvent(
  String? account,
  String started, {
  String? ended,
  bool live = false,
  int? minutes,
  String? reason,
  String platform = 'windows',
  String? version = '1.1.109+370',
  String? address = '10.0.0.5',
  bool estimated = false,
  String source = 'broker',
}) => {
  'kind': 'login',
  'account': account,
  'startedAt': started,
  'endedAt': ended,
  'live': live,
  'durationMs': minutes == null ? null : minutes * 60000,
  'estimated': estimated,
  'endReason': reason,
  'platform': platform,
  'version': version,
  'address': address,
  'source': source,
};

Map<String, dynamic> connectionEvent(
  String? account,
  String id,
  String name,
  String started, {
  String? ended,
  bool live = false,
  int? minutes,
  String? reason,
  String platform = 'windows',
  String? version = '1.1.109+370',
  String? address = '10.0.0.5',
  bool estimated = false,
}) => {
  'kind': 'connection',
  'account': account,
  'startedAt': started,
  'endedAt': ended,
  'live': live,
  'durationMs': minutes == null ? null : minutes * 60000,
  'estimated': estimated,
  'endReason': reason,
  'desktopId': id,
  'desktopName': name,
  'mode': 'stream',
  'activeMs': null,
  'platform': platform,
  'version': version,
  'address': address,
  'source': 'broker',
};

/// The events of [usageToday], newest first: seven, of three people.
List<Map<String, dynamic>> todayEvents() => [
  connectionEvent(
    'admin',
    'pve-150',
    '개발 VM',
    at(13, 29),
    live: true,
    minutes: 1,
  ),
  loginEvent(
    'lee',
    at(13, 10),
    live: true,
    minutes: 20,
    platform: 'android',
    version: '1.1.73',
    address: '10.0.0.31',
  ),
  connectionEvent(
    'kim',
    'pve-151',
    '디자인 VM',
    at(11, 5),
    ended: at(11, 47),
    minutes: 42,
    reason: 'client_stopped',
    address: '192.168.0.17',
  ),
  loginEvent(
    'admin',
    at(9, 0),
    live: true,
    minutes: 270,
  ),
  connectionEvent(
    'kim',
    'pve-149',
    'TESTER',
    at(8, 45),
    live: true,
    minutes: 285,
    address: '192.168.0.17',
  ),
  loginEvent(
    'kim',
    at(8, 40),
    live: true,
    minutes: 290,
    version: '1.1.108+369',
    address: '192.168.0.17',
  ),
  loginEvent(
    'lee',
    at(7, 55),
    ended: at(8, 25),
    minutes: 30,
    reason: 'session_idle_timeout',
    platform: 'android',
    version: '1.1.73',
    address: '10.0.0.31',
    estimated: true,
  ),
];

/// One row of 통계 as the server writes it.
Map<String, dynamic> rankRow({
  String? account,
  String? desktopId,
  String? desktopName,
  required List<int> minutes,
  List<int>? connections,
  int logins = 0,
  String? first,
  String? last,
  List<Map<String, dynamic>>? users,
}) {
  final daily = [for (final value in minutes) value * 60000];
  final perDay = connections ?? [for (final value in minutes) value > 0 ? 1 : 0];
  return {
    if (desktopId == null) 'account': account,
    if (desktopId != null) ...{
      'desktopId': desktopId,
      'desktopName': desktopName,
    },
    if (desktopId == null) 'logins': logins,
    'connections': perDay.fold<int>(0, (a, b) => a + b),
    'connectedMs': daily.fold<int>(0, (a, b) => a + b),
    'daily': daily,
    'dailyConnections': perDay,
    'firstAt': first,
    'lastAt': last,
    'activeMs': null,
    'users': ?users,
  };
}

/// 통계 of the [days] days up to [usageToday].
Map<String, dynamic> summaryAnswer(int days, {bool truncated = false}) {
  final keys = [
    for (var i = days - 1; i >= 0; i--) UsageDay.shift(usageToday, -i),
  ];
  // The last day carries today's minutes; earlier days a steady pattern.
  List<int> spread(int today, int other, {int every = 1}) => [
    for (var i = 0; i < days; i++)
      i == days - 1 ? today : ((days - 1 - i) % every == 0 ? other : 0),
  ];
  final kim = spread(327, 380), admin = spread(1, 95, every: 2);
  final lee = spread(0, 40, every: 3);
  final total = [for (var i = 0; i < days; i++) kim[i] + admin[i] + lee[i]];
  final first = at(8, 45, day: 29 - (days - 1)), last = at(13, 30);
  return {
    ..._zone(),
    'from': keys.first,
    'to': keys.last,
    'days': keys,
    'truncated': truncated,
    'recordingSince': at(0, 0, day: 1),
    'retentionDays': 730,
    'totals': rankRow(
      minutes: total,
      connections: [for (final value in total) value > 0 ? 3 : 0],
      logins: days * 4,
      first: first,
      last: last,
    )..remove('account'),
    'weekHours': weekHoursAnswer(keys, total),
    'peak': {'count': 3, 'at': at(11, 20)},
    'dailyPeak': [
      for (var i = 0; i < days; i++)
        total[i] == 0 ? 0 : (i == days - 1 ? 3 : 2),
    ],
    'platforms': {
      'windows': {
        'connections':
            [for (final value in total) value > 0 ? 3 : 0].fold<int>(0, (a, b) => a + b) -
            lee.where((value) => value > 0).length,
        'connectedMs':
            (total.fold<int>(0, (a, b) => a + b) - lee.fold<int>(0, (a, b) => a + b)) *
            60000,
      },
      'android': {
        'connections': lee.where((value) => value > 0).length,
        'connectedMs': lee.fold<int>(0, (a, b) => a + b) * 60000,
      },
    },
    'users': [
      rankRow(account: 'kim', minutes: kim, logins: days, first: first, last: last),
      rankRow(account: 'admin', minutes: admin, logins: days * 2, first: first, last: last),
      rankRow(account: 'lee', minutes: lee, logins: days, first: first, last: last),
    ],
    'desktops': [
      rankRow(
        desktopId: 'pve-149',
        desktopName: 'TESTER',
        minutes: [for (var i = 0; i < days; i++) kim[i] + lee[i]],
        first: first,
        last: last,
        users: [
          {
            'account': 'kim',
            'connections': days,
            'connectedMs': kim.fold<int>(0, (a, b) => a + b) * 60000,
          },
          {
            'account': 'lee',
            'connections': 1,
            'connectedMs': lee.fold<int>(0, (a, b) => a + b) * 60000,
          },
        ],
      ),
      rankRow(
        desktopId: 'pve-150',
        desktopName: '개발 VM',
        minutes: admin,
        first: first,
        last: last,
        users: [
          {
            'account': 'admin',
            'connections': days,
            'connectedMs': admin.fold<int>(0, (a, b) => a + b) * 60000,
          },
        ],
      ),
    ],
  };
}

/// The period before another, as 통계 holds a period against it: only kim,
/// five hours a day.
Map<String, dynamic> earlierAnswer(int days) {
  final minutes = List<int>.filled(days, 300);
  return summaryAnswer(days)
    ..['totals'] = (rankRow(minutes: minutes, logins: days)..remove('account'))
    ..['users'] = [rankRow(account: 'kim', minutes: minutes, logins: days)]
    ..['desktops'] = <Map<String, dynamic>>[];
}

/// The hours of the week (Monday 00:00 first) of [minutes] a day on [keys]:
/// each day's time laid out from nine o'clock on, an hour at a time, so the
/// 168 add up to the range's total.
List<int> weekHoursAnswer(List<String> keys, List<int> minutes) {
  final hours = List<int>.filled(168, 0);
  for (var i = 0; i < keys.length; i++) {
    final day = keys[i];
    final weekday =
        DateTime(
          int.parse(day.substring(0, 4)),
          UsageDay.month(day),
          UsageDay.dayOfMonth(day),
        ).weekday -
        1;
    var left = minutes[i];
    for (var hour = 9; left > 0; hour++) {
      final piece = hour >= 23 || left < 60 ? left : 60;
      hours[weekday * 24 + (hour > 23 ? 23 : hour)] += piece * 60000;
      left -= piece;
    }
  }
  return hours;
}

/// 타임라인 of [day] from the events of that day ([usageToday]'s by default).
Map<String, dynamic> timelineAnswer(
  String day, {
  List<Map<String, dynamic>>? events,
  bool truncated = false,
  String? now,
}) {
  final year = int.parse(day.substring(0, 4));
  final month = UsageDay.month(day), date = UsageDay.dayOfMonth(day);
  return {
    ..._zone(),
    'day': day,
    'start': DateTime(year, month, date).toUtc().toIso8601String(),
    'end': DateTime(year, month, date + 1).toUtc().toIso8601String(),
    'now': now ?? at(13, 30, second: 7),
    'truncated': truncated,
    'spans': [
      for (final event in (events ?? todayEvents()).reversed)
        {
          'kind': event['kind'],
          'account': event['account'],
          if (event['kind'] == 'connection') ...{
            'desktopId': event['desktopId'],
            'desktopName': event['desktopName'],
          },
          'startedAt': event['startedAt'],
          'endedAt': event['live'] == true ? null : event['endedAt'],
          'live': event['live'],
          'estimated': event['estimated'],
          'endReason': event['endReason'],
          'platform': event['platform'],
        },
    ],
  };
}

/// The three reads, answered from memory in the server's shape.
class FakeUsage implements UsageBrokerApi {
  FakeUsage({Map<String, List<Map<String, dynamic>>>? days, this.pageSize = 200})
    : days = days ?? {usageToday: todayEvents()};

  /// The events of each day, newest first.
  final Map<String, List<Map<String, dynamic>>> days;
  final int pageSize;
  bool offered = true;

  /// Every read, as `live`, `events FROM TO ACCOUNT PAGE` (everyone's: `*`)
  /// and `summary FROM TO`.
  final calls = <String>[];

  /// Thrown by every read while set.
  BrokerException? failure;

  /// Thrown by reads of that kind only.
  BrokerException? liveFailure, eventsFailure, summaryFailure;
  Map<String, dynamic> Function() live = liveAnswer;
  Map<String, dynamic> Function(int days) summary = summaryAnswer;

  /// A period that ended before [usageToday] (the one 통계 compares with).
  Map<String, dynamic> Function(int days) earlier = earlierAnswer;

  /// Held reads: an answer waits until its gate is completed.
  Completer<void>? liveGate, eventsGate, summaryGate;

  /// How long 지금 takes to answer or to fail (a slow path, a request that
  /// runs into its time limit).
  Duration? liveDelay;

  int count(String prefix) =>
      calls.where((call) => call.startsWith(prefix)).length;

  @override
  bool monitoringOffered(String token) => offered;

  /// What the server says it holds: 2 as of server 1.2.124, 1 before.
  int level = 2;

  /// The day's 타임라인; by default made from [days].
  Map<String, dynamic> Function(String day)? timeline;
  BrokerException? timelineFailure;
  Completer<void>? timelineGate;

  @override
  int monitoringLevel(String token) => offered ? level : 0;

  @override
  Future<UsageTimeline> usageTimeline(
    String token, {
    required String day,
  }) async {
    calls.add('timeline $day');
    if (level < 2) {
      throw const BrokerException('usage_timeline_unavailable', 404);
    }
    final gate = timelineGate;
    if (gate != null) await gate.future;
    if ((timelineFailure ?? failure) case final failure?) throw failure;
    return UsageTimeline.parse(
      timeline?.call(day) ?? timelineAnswer(day, events: days[day] ?? const []),
    );
  }

  @override
  Future<UsageLive> usageLive(String token) async {
    calls.add('live');
    final gate = liveGate;
    if (gate != null) await gate.future;
    if (liveDelay case final delay?) await Future<void>.delayed(delay);
    if ((liveFailure ?? failure) case final failure?) throw failure;
    final answer = live();
    if (level < 2) {
      // A server before 1.2.124 says nothing of a connection's picture.
      answer['connections'] = [
        for (final row in answer['connections'] as List)
          Map<String, dynamic>.of(row as Map<String, dynamic>)
            ..remove('screens')
            ..remove('fps')
            ..remove('kbps'),
      ];
    }
    return UsageLive.parse(answer);
  }

  @override
  Future<UsageEvents> usageEvents(
    String token, {
    required String from,
    required String to,
    String? account,
    int page = 1,
  }) async {
    calls.add('events $from $to ${account ?? '*'} $page');
    final gate = eventsGate;
    if (gate != null) await gate.future;
    if ((eventsFailure ?? failure) case final failure?) throw failure;
    final all = [
      for (final entry in days.entries)
        if (entry.key.compareTo(from) >= 0 && entry.key.compareTo(to) <= 0)
          ...entry.value,
    ];
    final mine = [
      for (final event in all)
        if (account == null || event['account'] == account) event,
    ];
    final counts = <String?, List<int>>{};
    for (final event in mine) {
      final entry = counts.putIfAbsent(event['account'] as String?, () => [0, 0]);
      entry[event['kind'] == 'login' ? 0 : 1]++;
    }
    final accounts = [
      for (final entry in counts.entries)
        {
          'account': entry.key,
          'logins': entry.value[0],
          'connections': entry.value[1],
        },
    ]..sort((a, b) {
      final x = (a['logins'] as int) + (a['connections'] as int);
      final y = (b['logins'] as int) + (b['connections'] as int);
      return y != x ? y - x : '${a['account']}'.compareTo('${b['account']}');
    });
    final start = (page - 1) * pageSize;
    return UsageEvents.parse({
      'protocol': usageProtocol,
      'timeZone': 'Asia/Seoul',
      'utcOffsetMinutes': usageNow().timeZoneOffset.inMinutes,
      'from': from,
      'to': to,
      'page': page,
      'pageSize': pageSize,
      'more': mine.length > start + pageSize,
      'counts': {
        'logins': mine.where((event) => event['kind'] == 'login').length,
        'connections': mine.where((event) => event['kind'] != 'login').length,
      },
      'accounts': accounts,
      'events': mine.skip(start).take(pageSize).toList(),
    });
  }

  @override
  Future<UsageSummary> usageSummary(
    String token, {
    required String from,
    required String to,
  }) async {
    calls.add('summary $from $to');
    final gate = summaryGate;
    if (gate != null) await gate.future;
    if ((summaryFailure ?? failure) case final failure?) throw failure;
    final answer = (to.compareTo(usageToday) < 0 ? earlier : summary)(
      UsageDay.between(from, to) + 1,
    );
    if (level < 2) {
      for (final key in const ['weekHours', 'peak', 'dailyPeak', 'platforms']) {
        answer.remove(key);
      }
    }
    return UsageSummary.parse(answer);
  }
}

/// Both apps' first screen with a server that has 모니터링: [role] is the
/// account's ("admin" or "user"), [usage.offered] what the list of desktops
/// said.
class UsageBroker extends FakeBroker implements UsageBrokerApi {
  UsageBroker({this.role = 'admin', FakeUsage? usage})
    : usage = usage ?? FakeUsage(),
      super([vm(), vm(id: 'pve-150', name: '개발 VM')]);
  final String role;
  final FakeUsage usage;
  int signIns = 0;

  @override
  Future<BrokerSession> login(String username, String password) async {
    calls.add('login');
    final now = DateTime.now().toUtc();
    return BrokerSession(
      token: 'synthetic-${++signIns}',
      username: username,
      role: role,
      expiresAt: now.add(const Duration(hours: 1)),
    );
  }

  @override
  bool monitoringOffered(String token) =>
      role == 'admin' && usage.monitoringOffered(token);

  @override
  int monitoringLevel(String token) =>
      role == 'admin' ? usage.monitoringLevel(token) : 0;

  @override
  Future<UsageTimeline> usageTimeline(String token, {required String day}) =>
      usage.usageTimeline(token, day: day);

  @override
  Future<UsageLive> usageLive(String token) => usage.usageLive(token);

  @override
  Future<UsageEvents> usageEvents(
    String token, {
    required String from,
    required String to,
    String? account,
    int page = 1,
  }) => usage.usageEvents(token, from: from, to: to, account: account, page: page);

  @override
  Future<UsageSummary> usageSummary(
    String token, {
    required String from,
    required String to,
  }) => usage.usageSummary(token, from: from, to: to);
}
