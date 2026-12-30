import 'dart:async';

import 'package:flutter/foundation.dart';

import 'broker_api.dart' show BrokerException;
import 'server_clock.dart';

/// 모니터링 in the app (app-monitoring-v1, server/src/usage.mjs): who is signed
/// in and connected now, one day's sign-ins and connections, and how long
/// each person and each desktop was connected over a range of days.
///
/// Only an administrator's sign-in may read it and only an administrator's
/// app shows it (the broker's list of desktops says `features.monitoring`).
/// The server knows connected time, never what a person did: every length
/// here is 연결 시간.
const usageProtocol = 'usage-v1';

enum UsagePlatform { windows, android, web, unknown }

UsagePlatform _platform(Object? value) => switch (value) {
  'windows' => UsagePlatform.windows,
  'android' => UsagePlatform.android,
  'web' => UsagePlatform.web,
  _ => UsagePlatform.unknown,
};

DateTime? _time(Object? value) =>
    value is String && value.length <= 40 ? DateTime.tryParse(value) : null;
String? _text(Object? value, int max) =>
    value is String && value.isNotEmpty && value.length <= max ? value : null;
int _count(Object? value) =>
    value is num && value.isFinite && value >= 0 ? value.floor() : 0;
final _version = RegExp(r'^\d{1,6}\.\d{1,6}\.\d{1,6}(?:\+\d{1,10})?$');
final _dayKey = RegExp(r'^\d{4}-\d\d-\d\d$');

/// The app's version without its build number ("1.1.108").
String? _appVersion(Object? value) =>
    value is String && _version.hasMatch(value)
    ? value.replaceFirst(RegExp(r'\+\d+$'), '')
    : null;

Map<String, dynamic> _checked(Map<String, dynamic> value) {
  if (value['protocol'] != usageProtocol) {
    throw const BrokerException('invalid_response');
  }
  return value;
}

List<int> _numbers(Object? value, int length) {
  final list = value is List ? value : const [];
  return [for (var i = 0; i < length; i++) i < list.length ? _count(list[i]) : 0];
}

/// A day of the server's calendar, "2026-12-29".
abstract final class UsageDay {
  static bool valid(String? day) => day != null && _dayKey.hasMatch(day);

  /// Calendar arithmetic on the key itself: no time zone takes part.
  static DateTime _date(String day) => DateTime.utc(
    int.parse(day.substring(0, 4)),
    int.parse(day.substring(5, 7)),
    int.parse(day.substring(8, 10)),
  );
  static String _key(DateTime date) =>
      '${date.year.toString().padLeft(4, '0')}-'
      '${date.month.toString().padLeft(2, '0')}-'
      '${date.day.toString().padLeft(2, '0')}';

  static String shift(String day, int days) =>
      _key(_date(day).add(Duration(days: days)));

  /// Days from [from] to [to] ([to] later: positive).
  static int between(String from, String to) =>
      _date(to).difference(_date(from)).inDays;

  /// 1 Monday … 7 Sunday.
  static int weekday(String day) => _date(day).weekday;
  static int month(String day) => _date(day).month;
  static int dayOfMonth(String day) => _date(day).day;

  /// The day [time] falls on where the clock is [offsetMinutes] ahead of UTC
  /// (the server's zone, as its answers state it).
  static String of(DateTime time, int offsetMinutes) =>
      _key(time.toUtc().add(Duration(minutes: offsetMinutes)));
}

/// One app that is signed in now.
@immutable
class UsageLogin {
  const UsageLogin({
    required this.account,
    required this.since,
    required this.platform,
    required this.version,
    required this.address,
    required this.connections,
    required this.desktops,
  });
  final String? account, version, address;
  final DateTime? since;
  final UsagePlatform platform;

  /// How many desktops this sign-in has open, and their names.
  final int connections;
  final List<String> desktops;

  static UsageLogin? parse(Object? value) {
    if (value is! Map) return null;
    final desktops = value['desktops'];
    return UsageLogin(
      account: _text(value['account'], 128),
      since: _time(value['since']),
      platform: _platform(value['platform']),
      version: _appVersion(value['version']),
      address: _text(value['address'], 64),
      connections: _count(value['connections']),
      desktops: [
        if (desktops is List)
          for (final name in desktops.take(32)) ?_text(name, 200),
      ],
    );
  }
}

/// One screen of a connection's picture, in pixels.
@immutable
class UsageScreen {
  const UsageScreen(this.width, this.height);
  final int width, height;

  static UsageScreen? parse(Object? value) {
    if (value is! Map) return null;
    final width = value['width'], height = value['height'];
    return width is int &&
            height is int &&
            width > 0 &&
            height > 0 &&
            width <= 16384 &&
            height <= 16384
        ? UsageScreen(width, height)
        : null;
  }
}

/// One desktop somebody is connected to now.
@immutable
class UsageConnection {
  const UsageConnection({
    required this.account,
    required this.desktopId,
    required this.desktopName,
    required this.since,
    required this.ready,
    required this.platform,
    required this.version,
    required this.address,
    this.screens = const [],
    this.fps,
    this.kbps,
  });
  final String? account, version, address;
  final String desktopId, desktopName;
  final DateTime? since;

  /// False while the picture is still being prepared.
  final bool ready;
  final UsagePlatform platform;

  /// The picture as the desktop's Host says it right now: the size of each
  /// screen, frames a second and kilobits a second. Empty and null where
  /// the server does not say (an older one, or a Host that is silent).
  final List<UsageScreen> screens;
  final double? fps;
  final int? kbps;

  static UsageConnection? parse(Object? value) {
    if (value is! Map) return null;
    final id = _text(value['desktopId'], 128);
    if (id == null) return null;
    return UsageConnection(
      account: _text(value['account'], 128),
      desktopId: id,
      desktopName: _text(value['desktopName'], 200) ?? id,
      since: _time(value['since']),
      ready: value['ready'] == true,
      platform: _platform(value['platform']),
      version: _appVersion(value['version']),
      address: _text(value['address'], 64),
      screens: [
        if (value['screens'] case final List screens)
          for (final item in screens.take(8)) ?UsageScreen.parse(item),
      ],
      fps: switch (value['fps']) {
        final num fps when fps.isFinite && fps >= 0 && fps <= 1000 =>
          fps.toDouble(),
        _ => null,
      },
      kbps: switch (value['kbps']) {
        final num kbps when kbps.isFinite && kbps >= 0 && kbps <= 10000000 =>
          kbps.round(),
        _ => null,
      },
    );
  }
}

/// 지금: who is signed in and connected, and today's counts.
@immutable
class UsageLive {
  const UsageLive({
    required this.checkedAt,
    required this.timeZone,
    required this.utcOffsetMinutes,
    required this.today,
    required this.todayLogins,
    required this.todayConnections,
    required this.people,
    required this.logins,
    required this.connections,
  });
  final DateTime checkedAt;

  /// The server's time zone by name ("Asia/Seoul") and its offset now.
  final String? timeZone;
  final int utcOffsetMinutes;

  /// The server's day now.
  final String today;
  final int todayLogins, todayConnections, people;
  final List<UsageLogin> logins;
  final List<UsageConnection> connections;

  static UsageLive parse(Map<String, dynamic> value) {
    _checked(value);
    final today = value['today'], offset = value['utcOffsetMinutes'];
    final checked = _time(value['checkedAt']);
    final day = today is Map ? today['date'] : null;
    final logins = value['logins'], connections = value['connections'];
    if (checked == null ||
        day is! String ||
        !UsageDay.valid(day) ||
        logins is! List ||
        connections is! List) {
      throw const BrokerException('invalid_response');
    }
    return UsageLive(
      checkedAt: checked,
      timeZone: _text(value['timeZone'], 64),
      utcOffsetMinutes: offset is int && offset.abs() <= 16 * 60 ? offset : 0,
      today: day,
      todayLogins: _count((today as Map)['logins']),
      todayConnections: _count(today['connections']),
      people: _count(value['people']),
      logins: [for (final item in logins.take(500)) ?UsageLogin.parse(item)],
      connections: [
        for (final item in connections.take(500)) ?UsageConnection.parse(item),
      ],
    );
  }

  /// The people of [logins] and [connections], those connected first (the
  /// one connected longest on top), then the rest by name.
  List<UsagePerson> get persons {
    final map = <String, UsagePerson>{};
    UsagePerson of(String? account) =>
        map.putIfAbsent(account ?? '', () => UsagePerson(account));
    for (final connection in connections) {
      of(connection.account).connections.add(connection);
    }
    for (final login in logins) {
      of(login.account).logins.add(login);
    }
    DateTime? first(UsagePerson person) => person.connections
        .map((c) => c.since)
        .whereType<DateTime>()
        .fold<DateTime?>(null, (a, b) => a == null || b.isBefore(a) ? b : a);
    return map.values.toList()..sort((a, b) {
      final busy = (b.connections.isEmpty ? 0 : 1) -
          (a.connections.isEmpty ? 0 : 1);
      if (busy != 0) return busy;
      final x = first(a), y = first(b);
      if (x != null && y != null && x != y) return x.compareTo(y);
      return (a.account ?? '').compareTo(b.account ?? '');
    });
  }
}

/// One person of 지금: their sign-ins and what they are connected to.
class UsagePerson {
  UsagePerson(this.account);

  /// Null: an account the server no longer knows by name.
  final String? account;
  final logins = <UsageLogin>[];
  final connections = <UsageConnection>[];
}

enum UsageEventKind { login, connection }

/// One sign-in or one connection of the history.
@immutable
class UsageEvent {
  const UsageEvent({
    required this.kind,
    required this.account,
    required this.startedAt,
    required this.endedAt,
    required this.live,
    required this.durationMs,
    required this.estimated,
    required this.endReason,
    required this.desktopId,
    required this.desktopName,
    required this.platform,
    required this.version,
    required this.address,
    required this.older,
  });
  final UsageEventKind kind;
  final String? account, endReason, desktopId, desktopName, version, address;
  final DateTime startedAt;
  final DateTime? endedAt;

  /// Still signed in, or still connected.
  final bool live;

  /// Null: the end is not known.
  final int? durationMs;

  /// The server worked the end out (no exact record of it).
  final bool estimated;
  final UsagePlatform platform;

  /// A record from before the server kept them itself.
  final bool older;

  static UsageEvent? parse(Object? value) {
    if (value is! Map) return null;
    final started = _time(value['startedAt']);
    final kind = switch (value['kind']) {
      'login' => UsageEventKind.login,
      'connection' => UsageEventKind.connection,
      _ => null,
    };
    if (started == null || kind == null) return null;
    final duration = value['durationMs'], reason = value['endReason'];
    return UsageEvent(
      kind: kind,
      account: _text(value['account'], 128),
      startedAt: started,
      endedAt: _time(value['endedAt']),
      live: value['live'] == true,
      durationMs: duration is num && duration.isFinite && duration >= 0
          ? duration.floor()
          : null,
      estimated: value['estimated'] == true,
      endReason: reason is String && RegExp(r'^[a-z][a-z0-9_]{0,47}$').hasMatch(reason)
          ? reason
          : null,
      desktopId: _text(value['desktopId'], 128),
      desktopName: _text(value['desktopName'], 200),
      platform: _platform(value['platform']),
      version: _appVersion(value['version']),
      address: _text(value['address'], 64),
      older: value['source'] == 'audit' || value['source'] == 'client',
    );
  }

  /// What a search looks through: the name, the address and the desktop.
  bool matches(String query) {
    final q = query.trim().toLowerCase();
    if (q.isEmpty) return true;
    return [account, address, desktopName, desktopId]
        .whereType<String>()
        .any((text) => text.toLowerCase().contains(q));
  }
}

/// How many sign-ins and connections an account has in a list of events.
@immutable
class UsageAccountCount {
  const UsageAccountCount(this.account, this.logins, this.connections);
  final String account;
  final int logins, connections;
  int get total => logins + connections;
}

/// One page of the history: the events that started in a range of days,
/// newest first, with the whole range's counts.
@immutable
class UsageEvents {
  const UsageEvents({
    required this.events,
    required this.more,
    required this.logins,
    required this.connections,
    required this.accounts,
  });
  final List<UsageEvent> events;

  /// Another page follows.
  final bool more;

  /// The whole range's counts (not only this page's).
  final int logins, connections;
  final List<UsageAccountCount> accounts;

  static UsageEvents parse(Map<String, dynamic> value) {
    _checked(value);
    final events = value['events'], counts = value['counts'];
    final accounts = value['accounts'];
    if (events is! List) throw const BrokerException('invalid_response');
    return UsageEvents(
      events: [for (final item in events.take(400)) ?UsageEvent.parse(item)],
      more: value['more'] == true,
      logins: counts is Map ? _count(counts['logins']) : 0,
      connections: counts is Map ? _count(counts['connections']) : 0,
      accounts: [
        if (accounts is List)
          for (final item in accounts.take(2000))
            if (item is Map && _text(item['account'], 128) != null)
              UsageAccountCount(
                item['account'] as String,
                _count(item['logins']),
                _count(item['connections']),
              ),
      ],
    );
  }
}

/// One connection or sign-in of a day's 타임라인.
@immutable
class UsageSpan {
  const UsageSpan({
    required this.kind,
    required this.account,
    required this.startedAt,
    required this.endedAt,
    required this.live,
    this.estimated = false,
    this.endReason,
    this.desktopId,
    this.desktopName,
    this.platform = UsagePlatform.unknown,
  });
  final UsageEventKind kind;
  final String? account, endReason, desktopId, desktopName;
  final DateTime startedAt;

  /// Null while it runs.
  final DateTime? endedAt;
  final bool live, estimated;
  final UsagePlatform platform;

  static UsageSpan? parse(Object? value) {
    if (value is! Map) return null;
    final started = _time(value['startedAt']), ended = _time(value['endedAt']);
    final kind = switch (value['kind']) {
      'login' => UsageEventKind.login,
      'connection' => UsageEventKind.connection,
      _ => null,
    };
    final live = value['live'] == true, reason = value['endReason'];
    // A line needs its two ends: one that is over says when.
    if (started == null || kind == null || (!live && ended == null)) {
      return null;
    }
    return UsageSpan(
      kind: kind,
      account: _text(value['account'], 128),
      startedAt: started,
      endedAt: live ? null : ended,
      live: live,
      estimated: value['estimated'] == true,
      endReason:
          reason is String && RegExp(r'^[a-z][a-z0-9_]{0,47}$').hasMatch(reason)
          ? reason
          : null,
      desktopId: _text(value['desktopId'], 128),
      desktopName: _text(value['desktopName'], 200),
      platform: _platform(value['platform']),
    );
  }

  /// The same as a row of the list, for the words both share.
  UsageEvent get event => UsageEvent(
    kind: kind,
    account: account,
    startedAt: startedAt,
    endedAt: endedAt,
    live: live,
    durationMs: endedAt?.difference(startedAt).inMilliseconds,
    estimated: estimated,
    endReason: endReason,
    desktopId: desktopId,
    desktopName: desktopName,
    platform: platform,
    version: null,
    address: null,
    older: false,
  );
}

/// One person's line of a day: what of their connections and sign-ins lies
/// inside the day.
class UsageLane {
  UsageLane(this.account);
  final String? account;
  final connections = <UsageSpan>[];
  final logins = <UsageSpan>[];

  /// Connected time inside the day.
  int connectedMs = 0;
}

/// 타임라인: everything that ran on one day of the server's calendar.
@immutable
class UsageTimeline {
  UsageTimeline({
    required this.day,
    required this.start,
    required this.end,
    required this.now,
    required this.truncated,
    required this.spans,
  });
  final String day;

  /// The day's first moment, the next day's, and the server's clock when it
  /// answered.
  final DateTime start, end, now;

  /// Too many records: only a part is here.
  final bool truncated;
  final List<UsageSpan> spans;

  static UsageTimeline parse(Map<String, dynamic> value) {
    _checked(value);
    final day = value['day'], spans = value['spans'];
    final start = _time(value['start']), end = _time(value['end']);
    final now = _time(value['now']);
    if (day is! String ||
        !UsageDay.valid(day) ||
        start == null ||
        end == null ||
        now == null ||
        !end.isAfter(start) ||
        end.difference(start) > const Duration(hours: 26) ||
        spans is! List) {
      throw const BrokerException('invalid_response');
    }
    return UsageTimeline(
      day: day,
      start: start,
      end: end,
      now: now,
      truncated: value['truncated'] == true,
      spans: [for (final item in spans.take(8200)) ?UsageSpan.parse(item)],
    );
  }

  /// How far the day has come: its end, or the server's clock on a day that
  /// is not over. Nothing is drawn past it.
  DateTime get until =>
      now.isBefore(end) ? (now.isAfter(start) ? now : start) : end;

  /// The part of [span] inside the day; null when none of it is.
  (DateTime, DateTime)? within(UsageSpan span) {
    final limit = until;
    final from = span.startedAt.isBefore(start) ? start : span.startedAt;
    final ended = span.endedAt ?? limit;
    final to = ended.isAfter(limit) ? limit : ended;
    return to.isAfter(from) ? (from, to) : null;
  }

  /// A line per person: the one connected longest on top, then by name.
  /// (This and the two below are worked out once: a window that counts the
  /// seconds asks for them at every beat.)
  late final List<UsageLane> lanes = List.unmodifiable(_lanes());

  List<UsageLane> _lanes() {
    final map = <String, UsageLane>{};
    for (final span in spans) {
      final part = within(span);
      if (part == null) continue;
      final lane = map.putIfAbsent(
        span.account ?? '',
        () => UsageLane(span.account),
      );
      if (span.kind == UsageEventKind.connection) {
        lane.connections.add(span);
        lane.connectedMs += part.$2.difference(part.$1).inMilliseconds;
      } else {
        lane.logins.add(span);
      }
    }
    return map.values.toList()..sort((a, b) {
      final time = b.connectedMs.compareTo(a.connectedMs);
      if (time != 0) return time;
      return (a.account ?? '').compareTo(b.account ?? '');
    });
  }

  /// How many connections ran at once over the day, as steps: from each
  /// moment on, that many (the first step is the day's start).
  late final List<(DateTime, int)> atOnce = List.unmodifiable(_atOnce());

  List<(DateTime, int)> _atOnce() {
    final edges = <(DateTime, int)>[];
    for (final span in spans) {
      if (span.kind != UsageEventKind.connection) continue;
      final part = within(span);
      if (part == null) continue;
      edges
        ..add((part.$1, 1))
        ..add((part.$2, -1));
    }
    // At one moment an end comes before a beginning: the two were not
    // beside each other.
    edges.sort((a, b) {
      final time = a.$1.compareTo(b.$1);
      return time != 0 ? time : a.$2.compareTo(b.$2);
    });
    final steps = <(DateTime, int)>[(start, 0)];
    var count = 0;
    for (var i = 0; i < edges.length; i++) {
      count += edges[i].$2;
      if (i + 1 < edges.length && edges[i + 1].$1 == edges[i].$1) continue;
      if (steps.last.$1 == edges[i].$1) {
        steps[steps.length - 1] = (edges[i].$1, count);
      } else if (steps.last.$2 != count) {
        steps.add((edges[i].$1, count));
      }
    }
    // What still runs ends where the day has come to: that is no step down,
    // and nothing is drawn from there on.
    final limit = until;
    while (steps.length > 1 && !steps.last.$1.isBefore(limit)) {
      steps.removeLast();
    }
    return steps;
  }

  /// The most at once, and since when.
  late final (int, DateTime?) most = _most();

  (int, DateTime?) _most() {
    var top = 0;
    DateTime? at;
    for (final (time, count) in atOnce) {
      if (count > top) {
        top = count;
        at = time;
      }
    }
    return (top, at);
  }
}

/// One row of the statistics: a person, or a desktop.
@immutable
class UsageRank {
  const UsageRank({
    required this.key,
    required this.name,
    required this.connectedMs,
    required this.connections,
    required this.logins,
    required this.daily,
    required this.dailyConnections,
    required this.firstAt,
    required this.lastAt,
    this.users = const [],
  });

  /// The login id, or the desktop's id. Null: an account without a name.
  final String? key;
  final String? name;
  final int connectedMs, connections, logins;

  /// Connected time and connections of each day of the range.
  final List<int> daily, dailyConnections;
  final DateTime? firstAt, lastAt;

  /// A desktop: who used it, the longest first.
  final List<UsageShare> users;

  /// On how many days of the range there was a connection.
  int get daysUsed => daily.where((value) => value > 0).length;

  static UsageRank? _parse(Object? value, int days, {required bool desktop}) {
    if (value is! Map) return null;
    final key = _text(value[desktop ? 'desktopId' : 'account'], 128);
    if (desktop && key == null) return null;
    final users = value['users'];
    return UsageRank(
      key: key,
      name: desktop ? _text(value['desktopName'], 200) ?? key : key,
      connectedMs: _count(value['connectedMs']),
      connections: _count(value['connections']),
      logins: _count(value['logins']),
      daily: _numbers(value['daily'], days),
      dailyConnections: _numbers(value['dailyConnections'], days),
      firstAt: _time(value['firstAt']),
      lastAt: _time(value['lastAt']),
      users: [
        if (desktop && users is List)
          for (final item in users.take(200))
            if (item is Map)
              UsageShare(
                _text(item['account'], 128),
                _count(item['connectedMs']),
                _count(item['connections']),
              ),
      ],
    );
  }
}

/// A person's part of a desktop's connected time.
@immutable
class UsageShare {
  const UsageShare(this.account, this.connectedMs, this.connections);
  final String? account;
  final int connectedMs, connections;
}

/// 통계: connected time per person and per desktop over a range of days.
@immutable
class UsageSummary {
  const UsageSummary({
    required this.days,
    required this.truncated,
    required this.total,
    required this.users,
    required this.desktops,
    this.weekHours,
    this.peak,
    this.peakAt,
    this.dailyPeak,
    this.platforms = const {},
  });

  /// The days of the range, oldest first.
  final List<String> days;

  /// Too many records: only a part was added up.
  final bool truncated;
  final UsageRank total;
  final List<UsageRank> users, desktops;

  /// Everyone's connected time in each hour of the week by the server's
  /// clock, Monday 00:00 first (168 values). Null: a server that does not
  /// say.
  final List<int>? weekHours;

  /// The most connections that ran at one moment in the range, when that
  /// was first, and the most of each day. Null: a server that does not say.
  final int? peak;
  final DateTime? peakAt;
  final List<int>? dailyPeak;

  /// Connections and connected time by the kind of app.
  final Map<UsagePlatform, UsageShare> platforms;

  /// How many people were connected at all in the range.
  int get people => users.where((row) => row.connectedMs > 0).length;

  /// The hour of the week with the most connected time: (weekday from 0
  /// Monday, hour, time). Null: nothing, or a server that does not say.
  (int, int, int)? get busiest {
    final hours = weekHours;
    if (hours == null) return null;
    var at = -1;
    for (var i = 0; i < hours.length; i++) {
      if (hours[i] > 0 && (at < 0 || hours[i] > hours[at])) at = i;
    }
    return at < 0 ? null : (at ~/ 24, at % 24, hours[at]);
  }

  static UsageSummary parse(Map<String, dynamic> value) {
    _checked(value);
    final days = value['days'], users = value['users'];
    final desktops = value['desktops'];
    if (days is! List ||
        days.isEmpty ||
        days.length > 366 ||
        days.any((day) => day is! String || !UsageDay.valid(day)) ||
        users is! List ||
        desktops is! List) {
      throw const BrokerException('invalid_response');
    }
    final count = days.length;
    final total = UsageRank._parse(value['totals'], count, desktop: false);
    if (total == null) throw const BrokerException('invalid_response');
    final hours = value['weekHours'], peak = value['peak'];
    final daily = value['dailyPeak'], platforms = value['platforms'];
    final most = peak is Map ? peak['count'] : null;
    return UsageSummary(
      weekHours: hours is List && hours.length == 168
          ? _numbers(hours, 168)
          : null,
      peak: most is int && most >= 0 ? most : null,
      peakAt: peak is Map ? _time(peak['at']) : null,
      dailyPeak: daily is List && daily.length == count
          ? _numbers(daily, count)
          : null,
      platforms: {
        if (platforms is Map)
          for (final MapEntry(:key, :value) in platforms.entries)
            if (value is Map)
              _platform(key): UsageShare(
                null,
                _count(value['connectedMs']),
                _count(value['connections']),
              ),
      },
      days: days.cast<String>(),
      truncated: value['truncated'] == true,
      total: total,
      users: [
        for (final item in users.take(2000))
          ?UsageRank._parse(item, count, desktop: false),
      ],
      desktops: [
        for (final item in desktops.take(2000))
          ?UsageRank._parse(item, count, desktop: true),
      ],
    );
  }
}

/// The three reads. A server before them answers 404; whoever is not an
/// administrator gets 403.
abstract interface class UsageBrokerApi {
  /// Whether the server's latest list of desktops for [token] said it offers
  /// 모니터링 to this account. False for a person, and with an older server:
  /// nothing then shows it.
  bool monitoringOffered(String token);

  /// What the server's 모니터링 holds for this account: 0 nothing, 1 the
  /// three reads below, 2 also the day's [usageTimeline], a connection's
  /// picture in [usageLive] and the hours of the week in [usageSummary].
  int monitoringLevel(String token);

  Future<UsageLive> usageLive(String token);

  /// Everything that ran on [day] (the server's): asked only at level 2.
  Future<UsageTimeline> usageTimeline(String token, {required String day});

  /// The sign-ins and connections that started from [from] to [to] (the
  /// server's days), newest first, 200 a page; of one [account] if given.
  Future<UsageEvents> usageEvents(
    String token, {
    required String from,
    required String to,
    String? account,
    int page = 1,
  });

  Future<UsageSummary> usageSummary(
    String token, {
    required String from,
    required String to,
  });
}

/// Why a read failed, as the window says it.
enum UsageFailure {
  /// The network, or the server is away.
  unreachable,

  /// The account is no administrator (any more).
  notAdministrator,

  /// The server has no such reads (an older one).
  unsupported,

  /// Too many reads in a minute.
  busy,

  /// The sign-in ended.
  signedOut,

  /// Anything else, with the server's code.
  other;

  static UsageFailure of(Object error) {
    if (error is! BrokerException) return UsageFailure.other;
    // The server answered, with something this app cannot read.
    if (error.code == 'invalid_response') return UsageFailure.other;
    return switch (error.status) {
      401 => UsageFailure.signedOut,
      403 => UsageFailure.notAdministrator,
      404 || 405 => UsageFailure.unsupported,
      429 => UsageFailure.busy,
      0 || 502 || 503 || 504 => UsageFailure.unreachable,
      _ => UsageFailure.other,
    };
  }
}

/// A value that is being read, was read, or could not be read. A value read
/// before stays while it is read again, and when that fails.
@immutable
class UsageRead<T> {
  const UsageRead({this.value, this.failure, this.loading = false});
  final T? value;
  final UsageFailure? failure;
  final bool loading;

  UsageRead<T> get reading => UsageRead(value: value, loading: true);
  UsageRead<T> failed(UsageFailure failure) =>
      UsageRead(value: value, failure: failure);
}

/// The period of the statistics.
enum UsageRange {
  today(1),
  week(7),
  month(30);

  const UsageRange(this.days);
  final int days;
}

/// What the 모니터링 window shows: it reads the server, keeps the choices
/// (day, person, period) and tells its listeners.
///
/// 지금 is read every [liveInterval] while [active]; the day of the history
/// is read again with it when that day is today. Nothing is read while the
/// window cannot be seen.
class UsageMonitor extends ChangeNotifier {
  UsageMonitor({
    required this._api,
    required this._token,
    this.liveInterval = const Duration(seconds: 5),
    this.todayInterval = const Duration(seconds: 30),
    DateTime Function()? clock,
  }) : _clock = clock ?? serverNow;
  final UsageBrokerApi _api;
  final String _token;
  final Duration liveInterval, todayInterval;
  final DateTime Function() _clock;

  bool _closed = false, _active = true;
  Timer? _timer;
  int _historySequence = 0, _statsSequence = 0;
  int _timelineSequence = 0, _calendarSequence = 0;
  Future<void>? _pulseFlight;
  bool _pulseAgain = false;
  Future<void>? _liveReading;
  DateTime? _historyRead, _statsRead, _timelineRead, _pulseRead, _calendarRead;
  String? _calendarDay;

  UsageRead<UsageLive> live = const UsageRead();

  /// The day of the history; null is the server's today.
  String? _day;

  /// One account's history, or everyone's (null).
  String? who;

  /// The pages of the chosen day read so far.
  UsageRead<List<UsageEvents>> history = const UsageRead();

  /// The whole day's counts per account: they stay while one account's
  /// events are shown.
  UsageEvents? dayCounts;
  bool historyMore = false, historyReadingMore = false;

  /// The day has more than the pages read at most ([historyPages]): the list
  /// ends there, and says so.
  bool historyCapped = false;

  /// As many pages of a day as are read and kept: 10,000 records.
  static const historyPages = 50;

  UsageRange range = UsageRange.week;
  UsageRead<UsageSummary> stats = const UsageRead();

  /// The period of the same length right before [stats]' (for "more or
  /// less than before"). Null until read, and where it could not be.
  UsageSummary? statsBefore;
  (String, String)? _beforeSpan;

  /// The last [calendarWeeks] weeks, day by day, for a person's or a
  /// desktop's calendar. Read when a row is opened.
  UsageRead<UsageSummary> calendar = const UsageRead();
  static const calendarWeeks = 12;

  /// Today as a timeline, for 지금's "at once" chart.
  UsageRead<UsageTimeline> pulse = const UsageRead();

  /// The chosen day of the history as a timeline.
  UsageRead<UsageTimeline> timeline = const UsageRead();

  /// What the server holds for this account (see
  /// [UsageBrokerApi.monitoringLevel]).
  int get level => _api.monitoringLevel(_token);

  /// The server has the day's timeline, a picture's figures and the hours
  /// of the week. Without it the window shows what the three reads hold.
  bool get rich => level >= 2;

  /// Which of them the window shows, so only that is read on the timer.
  bool watchHistory = false, watchStats = false;
  bool watchNow = true, watchTimeline = false;

  /// The window looks for something in the chosen day (a search, one kind
  /// only): the day is then read to its end, page after page, so that what
  /// is found is all there is. A day of up to 200 events is one page.
  bool get wholeDay => _wholeDay;
  bool _wholeDay = false;
  set wholeDay(bool value) {
    if (_wholeDay == value || _closed) return;
    _wholeDay = value;
    _readOn();
  }

  /// True while the rest of the day is still being read for a search.
  bool get readingWholeDay =>
      _wholeDay && historyMore && history.value != null && history.failure == null;

  void _readOn() {
    if (readingWholeDay && !historyReadingMore) unawaited(readMoreHistory());
  }

  /// The server's today, or this device's until the server said it.
  String get today =>
      live.value?.today ?? UsageDay.of(_clock(), _clock().timeZoneOffset.inMinutes);
  String get day => _day ?? today;
  bool get onToday => day == today;

  /// The oldest day the history goes back to (records are kept two years).
  String get firstDay => UsageDay.shift(today, -730);

  /// The first and last day of the statistics' period.
  (String, String) get span =>
      (UsageDay.shift(today, 1 - range.days), today);

  void start() {
    if (_closed || _timer != null) return;
    unawaited(readLive());
    _timer = Timer.periodic(liveInterval, (_) => _tick());
  }

  /// False while the window cannot be seen: nothing is read then, and one
  /// read follows as soon as it can be seen again.
  set active(bool value) {
    if (_active == value || _closed) return;
    _active = value;
    if (value) _tick();
  }

  void _tick() {
    if (_closed || !_active) return;
    // A sign-in that ended or lost its role is not asked again and again.
    final failure = live.failure;
    if (failure == UsageFailure.signedOut ||
        failure == UsageFailure.notAdministrator ||
        failure == UsageFailure.unsupported) {
      return;
    }
    unawaited(readLive());
    final now = _clock();
    bool due(DateTime? last, Duration every) =>
        last == null || now.difference(last).isNegative || now.difference(last) >= every;
    if (watchHistory && onToday && !history.loading && !historyReadingMore &&
        due(_historyRead, todayInterval)) {
      unawaited(readHistory(quiet: true));
    }
    if (watchStats && !stats.loading && due(_statsRead, todayInterval * 2)) {
      unawaited(readStats(quiet: true));
    }
    if (rich && watchNow && !pulse.loading && due(_pulseRead, todayInterval)) {
      unawaited(readPulse());
    }
    if (rich &&
        watchTimeline &&
        onToday &&
        !timeline.loading &&
        due(_timelineRead, todayInterval)) {
      unawaited(readTimeline(quiet: true));
    }
  }

  void _changed() {
    if (!_closed) notifyListeners();
  }

  /// A read failed with [error]: [keep] with the failure beside what was
  /// read before. An account that may not read it (signed out, or no
  /// administrator any more) keeps nothing of what it read.
  UsageRead<T> _failed<T>(UsageRead<T> keep, Object error) {
    final failure = UsageFailure.of(error);
    if (failure != UsageFailure.signedOut &&
        failure != UsageFailure.notAdministrator) {
      return keep.failed(failure);
    }
    live = UsageRead(failure: failure);
    history = UsageRead(failure: failure);
    stats = UsageRead(failure: failure);
    pulse = UsageRead(failure: failure);
    timeline = UsageRead(failure: failure);
    calendar = UsageRead(failure: failure);
    statsBefore = null;
    _beforeSpan = null;
    dayCounts = null;
    historyMore = historyReadingMore = historyCapped = false;
    return UsageRead(failure: failure);
  }

  /// Who is signed in and connected now. One read at a time: the timer comes
  /// every 5 seconds and a request may take 15 to fail, so a read that began
  /// while another is on its way joins that one. (Were each to take the
  /// other's place, a path that answers slowly or not at all would never be
  /// told: no answer and no failure would ever be the newest.)
  Future<void> readLive() => _liveReading ??= _readLive().whenComplete(() {
    _liveReading = null;
  });

  Future<void> _readLive() async {
    if (_closed) return;
    if (live.value == null && !live.loading) {
      live = live.reading;
      _changed();
    }
    try {
      final value = await _api.usageLive(_token);
      if (_closed) return;
      final before = live.value?.today;
      live = UsageRead(value: value);
      // Today's line under 지금 is the server's day: asked for as soon as
      // the first answer says which day that is, not a beat later.
      if (rich && watchNow && _pulseRead == null) unawaited(readPulse());
      // Midnight passed on the server: "today" moved on with it.
      if (before != null && before != value.today) {
        if (_day == null && watchHistory) unawaited(readHistory());
        if (_day == null && watchTimeline) unawaited(readTimeline());
        if (watchNow) unawaited(readPulse());
      }
    } catch (error) {
      if (_closed) return;
      live = _failed(live, error);
    }
    _changed();
  }

  /// Another day, or another person's part of it.
  void chooseDay(String? value) {
    final next = value == null || value.compareTo(today) >= 0
        ? null
        : (value.compareTo(firstDay) < 0 ? firstDay : value);
    if (next == _day) return;
    _day = next;
    who = null;
    dayCounts = null;
    history = const UsageRead();
    timeline = const UsageRead();
    // A timeline still on its way is of the day that was left.
    _timelineSequence++;
    _timelineRead = null;
    unawaited(readHistory());
    if (watchTimeline) unawaited(readTimeline());
  }

  /// Today's timeline for 지금. A failure keeps what was read; the chart
  /// then stands still, and the line under the header says why.
  ///
  /// One read at a time. Asked for while one is on its way, that one is not
  /// thrown away (with a slow server and somebody coming or going all the
  /// time no answer would ever be shown): it is shown, and one more follows
  /// it for what changed meanwhile.
  Future<void> readPulse() {
    if (_closed || !rich) return Future<void>.value();
    final flight = _pulseFlight;
    if (flight != null) {
      _pulseAgain = true;
      return flight;
    }
    late final Future<void> mine;
    mine = _pulseFlight = _readPulse().whenComplete(() {
      if (identical(_pulseFlight, mine)) _pulseFlight = null;
      if (_pulseAgain) {
        _pulseAgain = false;
        unawaited(readPulse());
      }
    });
    return mine;
  }

  Future<void> _readPulse() async {
    final day = today;
    _pulseRead = _clock();
    try {
      final value = await _api.usageTimeline(_token, day: day);
      if (_closed) return;
      // The server's day is another one than when this was asked (midnight
      // passed, or its first answer named a day this device is not in):
      // that line is not today's, and today's is read right after.
      if (day != today) {
        _pulseAgain = true;
        return;
      }
      pulse = UsageRead(value: value);
    } catch (error) {
      if (_closed) return;
      pulse = _failed(pulse, error);
    }
    _changed();
  }

  /// The chosen day as a timeline. [quiet]: what is on screen stays until
  /// the answer is here.
  Future<void> readTimeline({bool quiet = false}) async {
    if (_closed || !rich) return;
    final sequence = ++_timelineSequence;
    final day = this.day;
    _timelineRead = _clock();
    if (!quiet) {
      timeline = timeline.reading;
      _changed();
    }
    try {
      final value = await _api.usageTimeline(_token, day: day);
      if (_closed || sequence != _timelineSequence || day != this.day) return;
      timeline = UsageRead(value: value);
    } catch (error) {
      if (_closed || sequence != _timelineSequence || day != this.day) return;
      timeline = _failed(timeline, error);
    }
    _changed();
  }

  void chooseWho(String? account) {
    if (account == who) return;
    who = account;
    history = const UsageRead();
    unawaited(readHistory());
  }

  /// Reads the chosen day from its first page. [quiet]: the list on screen
  /// stays as it is until the answer is here (the timer's read).
  Future<void> readHistory({bool quiet = false}) async {
    if (_closed) return;
    final sequence = ++_historySequence;
    final day = this.day, who = this.who;
    // Pages read so far are read again, so a longer list keeps its length.
    final pages = quiet ? (history.value?.length ?? 1).clamp(1, 50) : 1;
    _historyRead = _clock();
    if (!quiet) {
      history = history.reading;
      historyReadingMore = false;
      _changed();
    }
    try {
      final list = <UsageEvents>[];
      for (var page = 1; page <= pages; page++) {
        final value = await _api.usageEvents(
          _token,
          from: day,
          to: day,
          account: who,
          page: page,
        );
        if (_closed || sequence != _historySequence) return;
        list.add(value);
        if (!value.more) break;
      }
      // Everyone's first page carries the day's counts per person; while one
      // person is shown they are read beside it (again on the timer's read,
      // so the others' counts follow the day too).
      if (who == null) {
        dayCounts = list.first;
      } else if (dayCounts == null || quiet) {
        final all = await _api.usageEvents(_token, from: day, to: day);
        if (_closed || sequence != _historySequence) return;
        dayCounts = all;
      }
      history = UsageRead(value: list);
      historyMore = list.last.more && list.length < historyPages;
      historyCapped = list.last.more && !historyMore;
    } catch (error) {
      if (_closed || sequence != _historySequence) return;
      history = _failed(history, error);
    }
    _changed();
    _readOn();
  }

  /// The next page of the chosen day (더 보기).
  Future<void> readMoreHistory() async {
    final pages = history.value;
    if (_closed || pages == null || !historyMore || historyReadingMore) return;
    final sequence = _historySequence;
    historyReadingMore = true;
    _changed();
    try {
      final value = await _api.usageEvents(
        _token,
        from: day,
        to: day,
        account: who,
        page: pages.length + 1,
      );
      if (_closed) return;
      // The day was read anew meanwhile (새로고침, another day or person):
      // that read has the list, and this page is not added to it. The
      // button is given back all the same.
      if (sequence == _historySequence) {
        history = UsageRead(value: [...pages, value]);
        historyMore = value.more && pages.length + 1 < historyPages;
        historyCapped = value.more && !historyMore;
      }
    } catch (error) {
      if (_closed) return;
      if (sequence == _historySequence) history = _failed(history, error);
    }
    historyReadingMore = false;
    _changed();
    _readOn();
  }

  /// Every event of the chosen day read so far, newest first. A row is there
  /// once: one that began between two pages moves the later rows down, and
  /// the next page begins with a row the page before ended with.
  List<UsageEvent> get events {
    final seen = <(UsageEventKind, int, String?, String?, UsagePlatform, String?)>{};
    return [
      for (final page in history.value ?? const <UsageEvents>[])
        for (final event in page.events)
          if (seen.add((
            event.kind,
            event.startedAt.microsecondsSinceEpoch,
            event.account,
            event.desktopId,
            event.platform,
            event.address,
          )))
            event,
    ];
  }

  void chooseRange(UsageRange value) {
    if (value == range) return;
    range = value;
    stats = const UsageRead();
    unawaited(readStats());
  }

  Future<void> readStats({bool quiet = false}) async {
    if (_closed) return;
    final sequence = ++_statsSequence;
    final (from, to) = span;
    _statsRead = _clock();
    // The period before, of the same length, beside it: it only says "more
    // or less than before", so its failure takes nothing away. Those days
    // are over: they are read once for a period, not on every beat.
    final earlier = (UsageDay.shift(from, -range.days), UsageDay.shift(from, -1));
    final known = _beforeSpan == earlier ? statsBefore : null;
    if (!quiet) {
      stats = stats.reading;
      statsBefore = known;
      _changed();
    }
    final before = known != null
        ? Future<UsageSummary?>.value(known)
        : _api
              .usageSummary(_token, from: earlier.$1, to: earlier.$2)
              .then<UsageSummary?>((value) => value)
              .catchError((Object _) => null);
    try {
      final value = await _api.usageSummary(_token, from: from, to: to);
      final was = await before;
      if (_closed || sequence != _statsSequence) return;
      stats = UsageRead(value: value);
      statsBefore = was;
      _beforeSpan = was == null ? null : earlier;
    } catch (error) {
      await before;
      if (_closed || sequence != _statsSequence) return;
      stats = _failed(stats, error);
    }
    _changed();
  }

  /// The first and last day of the calendar: whole weeks from a Monday,
  /// the last one up to today.
  (String, String) get calendarSpan => (
    UsageDay.shift(
      today,
      1 - UsageDay.weekday(today) - 7 * (calendarWeeks - 1),
    ),
    today,
  );

  /// The calendar's days, read once and again when it is five minutes old
  /// or the day changed.
  Future<void> readCalendar() async {
    if (_closed || calendar.loading) return;
    final now = _clock(), last = _calendarRead;
    if (calendar.value != null &&
        _calendarDay == today &&
        last != null &&
        !now.difference(last).isNegative &&
        now.difference(last) < const Duration(minutes: 5)) {
      return;
    }
    final sequence = ++_calendarSequence;
    final (from, to) = calendarSpan;
    calendar = calendar.reading;
    _changed();
    try {
      final value = await _api.usageSummary(_token, from: from, to: to);
      if (_closed || sequence != _calendarSequence) return;
      calendar = UsageRead(value: value);
      _calendarRead = _clock();
      _calendarDay = to;
    } catch (error) {
      if (_closed || sequence != _calendarSequence) return;
      calendar = _failed(calendar, error);
    }
    _changed();
  }

  /// 새로고침: everything the window shows, now.
  Future<void> refresh() => Future.wait([
    readLive(),
    if (watchHistory) readHistory(quiet: history.value != null),
    if (watchStats) readStats(quiet: stats.value != null),
    if (watchNow) readPulse(),
    if (watchTimeline) readTimeline(quiet: timeline.value != null),
  ]);

  @override
  void dispose() {
    _closed = true;
    _timer?.cancel();
    _timer = null;
    super.dispose();
  }
}
