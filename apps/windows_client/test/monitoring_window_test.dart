// 모니터링 inside the app (lib/ui/monitoring_window.dart) on a PC: what an
// administrator sees in 지금, 내역 and 통계, who gets the button at all, and
// that nothing of it stays on a screen whose sign-in ended.
// In-process fixtures only: no server, VM or installed app.
import 'dart:async';
import 'dart:io';
import 'dart:ui' as ui;

import 'package:flutter/material.dart';
import 'package:flutter/rendering.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/app.dart';
import 'package:multitap_client/data/appearance_settings.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/l10n/l10n.dart';
import 'package:multitap_client/ui/monitoring_window.dart';
import 'package:multitap_client/ui/themed_app.dart';

import 'auth_flow_test.dart' show TestLoginMemory, fixtureOrigin;
import 'helpers/both_devices.dart' show BothWatch, loadProductFonts;
import 'helpers/usage_fixture.dart';
import 'i18n/hangul_audit.dart';

final window = find.byKey(const Key('monitoring-window'));
final status = find.byKey(const Key('monitoring-status'));
final failureLine = find.byKey(const Key('monitoring-failure'));
Finder value(String name) => find.byKey(Key('monitoring-value-$name'));
Finder person(String name) => find.byKey(ValueKey('monitoring-person-$name'));
Finder textIn(Finder of, String text) =>
    find.descendant(of: of, matching: find.text(text));
Finder who(String account) => find.byKey(ValueKey('monitoring-who-$account'));
Finder rank(String key) => find.byKey(ValueKey('monitoring-rank-$key'));
Finder rankTime(String key) => find.byKey(ValueKey('monitoring-rank-time-$key'));
Finder detail(String key) => find.byKey(ValueKey('monitoring-detail-$key'));
String text(WidgetTester t, Finder finder) => t.widget<Text>(finder).data!;

/// What a press asked the server last (지금 is read on its own beat between).
String asked(FakeUsage api) => api.calls.lastWhere((call) => call != 'live');

/// A picture for a person to look at, only where MONITORING_CAPTURE_DIR asks
/// for it.
Future<void> monitoringPicture(
  WidgetTester t,
  GlobalKey boundary,
  String name,
) async {
  final folder = Platform.environment['MONITORING_CAPTURE_DIR'];
  if (folder == null) return;
  await t.runAsync(() async {
    final image =
        await (boundary.currentContext!.findRenderObject()
                as RenderRepaintBoundary)
            .toImage(pixelRatio: 2);
    final bytes = await image.toByteData(format: ui.ImageByteFormat.png);
    image.dispose();
    await Directory(folder).create(recursive: true);
    await File('$folder/$name.png').writeAsBytes(bytes!.buffer.asUint8List());
  });
}

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  setUpAll(loadProductFonts);
  tearDown(() => AppLanguageController.instance.select(AppLanguage.auto));

  final boundary = GlobalKey();

  /// The window over a plain page, opened by its own function.
  Future<FakeUsage> open(
    WidgetTester t, {
    FakeUsage? api,
    Size size = const Size(1280, 800),
    double scale = 1,
    ThemeMode mode = ThemeMode.light,
    bool Function()? current,
    String? self = 'admin',
  }) async {
    final usage = api ?? FakeUsage();
    t.view.devicePixelRatio = 1;
    t.view.physicalSize = size;
    t.platformDispatcher.textScaleFactorTestValue = scale;
    addTearDown(t.view.reset);
    addTearDown(t.platformDispatcher.clearTextScaleFactorTestValue);
    final appearance = AppAppearance(mode: mode);
    addTearDown(appearance.dispose);
    await t.pumpWidget(
      RepaintBoundary(
        key: boundary,
        child: ThemedApp(
          key: UniqueKey(),
          appearance: appearance,
          home: Scaffold(
            body: Builder(
              builder: (context) => Center(
                child: TextButton(
                  key: const Key('open'),
                  onPressed: () => unawaited(
                    showMonitoring(
                      context,
                      api: usage,
                      token: 'token',
                      self: self,
                      current: current,
                      clock: usageNow,
                    ),
                  ),
                  child: const Text('open'),
                ),
              ),
            ),
          ),
        ),
      ),
    );
    await t.pumpAndSettle();
    await t.tap(find.byKey(const Key('open')));
    await t.pumpAndSettle();
    return usage;
  }

  Future<void> tab(WidgetTester t, String name) async {
    await t.tap(find.byKey(Key('monitoring-tab-$name')));
    await t.pumpAndSettle();
  }

  Future<void> done(WidgetTester t) async {
    expect(t.takeException(), isNull);
    await t.pumpWidget(const SizedBox.shrink());
    await t.pump(const Duration(seconds: 1));
  }

  testWidgets('지금: who is signed in and connected, since when and for how long', (
    t,
  ) async {
    await open(t);
    expect(text(t, find.byKey(const Key('monitoring-title'))), '모니터링');
    expect(text(t, status), '13:30:07 기준');
    expect(text(t, value('people')), '3명');
    expect(text(t, value('connected')), '2개');
    expect(text(t, value('logins')), '7회');
    expect(text(t, value('connections')), '5회');
    // The connected first, the longest on top; then who is only signed in.
    final tops = [for (final name in ['kim', 'admin', 'lee']) t.getTopLeft(person(name)).dy];
    expect(tops, orderedEquals([...tops]..sort()));
    expect(textIn(person('kim'), '접속 중'), findsOneWidget);
    expect(
      t.getRect(person('kim')).right - t.getRect(textIn(person('kim'), '접속 중')).right,
      lessThan(16),
    );
    expect(textIn(person('kim'), 'TESTER'), findsOneWidget);
    expect(textIn(person('kim'), 'Windows 1.1.109 · 192.168.0.17'), findsOneWidget);
    expect(textIn(person('kim'), '08:45부터'), findsOneWidget);
    expect(textIn(person('kim'), '4시간 45분'), findsOneWidget);
    // The sign-in under it, by the app it was made with.
    expect(textIn(person('kim'), 'Windows 1.1.108 · 192.168.0.17'), findsOneWidget);
    expect(textIn(person('kim'), '08:40부터'), findsOneWidget);
    // Whoever looks is marked; a picture still being prepared says so.
    expect(
      find.descendant(of: person('admin'), matching: find.byKey(const Key('monitoring-me'))),
      findsOneWidget,
    );
    expect(find.byKey(const Key('monitoring-me')), findsOneWidget);
    expect(textIn(person('admin'), '개발 VM'), findsOneWidget);
    expect(textIn(person('admin'), '준비 중'), findsOneWidget);
    expect(textIn(person('admin'), 'Android 1.1.73 · 10.0.0.21'), findsOneWidget);
    expect(textIn(person('admin'), '40분'), findsOneWidget);
    expect(textIn(person('lee'), '로그인 중'), findsOneWidget);
    expect(textIn(person('lee'), '20분'), findsOneWidget);
    // Read aloud, a card begins with the account, not with the letter in its
    // round mark.
    final reader = t.ensureSemantics();
    for (final name in ['kim', 'admin', 'lee']) {
      final read = t.getSemantics(person(name)).label;
      expect(read.split('\n').first.trim().length, greaterThan(1), reason: read);
    }
    reader.dispose();
    await monitoringPicture(t, boundary, 'win-now-ko');
    await done(t);
  });

  testWidgets('지금 in English', (t) async {
    await AppLanguageController.instance.select(AppLanguage.en);
    await open(t);
    expect(text(t, find.byKey(const Key('monitoring-title'))), 'Monitoring');
    expect(text(t, status), 'As of 13:30:07');
    expect(text(t, value('people')), '3');
    expect(textIn(person('kim'), 'Connected'), findsOneWidget);
    expect(textIn(person('kim'), 'Since 08:45'), findsOneWidget);
    expect(textIn(person('kim'), '4 h 45 min'), findsOneWidget);
    expect(textIn(person('admin'), 'Preparing'), findsOneWidget);
    expect(textIn(person('lee'), 'Signed in'), findsOneWidget);
    await monitoringPicture(t, boundary, 'win-now-en');
    await done(t);
  });

  testWidgets('지금 follows the server without a press', (t) async {
    final api = await open(t);
    expect(api.count('live'), 1);
    api.live = () => liveAnswer(
      checkedAt: at(13, 30, second: 12),
      logins: [loginRow('kim', 'windows', at(8, 40))],
      connections: [],
      todayLogins: 8,
    );
    await t.pump(const Duration(seconds: 5));
    await t.pump();
    expect(text(t, status), '13:30:12 기준');
    expect(text(t, value('people')), '1명');
    expect(text(t, value('connected')), '0개');
    expect(text(t, value('logins')), '8회');
    expect(person('lee'), findsNothing);
    expect(textIn(person('kim'), '로그인 중'), findsOneWidget);
    // 새로고침 asks at once.
    final before = api.count('live');
    await t.tap(find.byKey(const Key('monitoring-refresh')));
    await t.pumpAndSettle();
    expect(api.count('live'), before + 1);
    await done(t);
  });

  testWidgets('nobody signed in is said in one line', (t) async {
    await open(
      t,
      api: FakeUsage()..live = () => liveAnswer(logins: [], connections: []),
    );
    expect(text(t, find.byKey(const Key('monitoring-empty'))), '지금 로그인한 사람이 없어요.');
    expect(text(t, value('people')), '0명');
    await done(t);
  });

  testWidgets('내역: the day\'s sign-ins and connections, by person, with a search', (
    t,
  ) async {
    final api = await open(t);
    await tab(t, 'history');
    expect(asked(api), 'events $usageToday $usageToday * 1');
    expect(text(t, find.byKey(const Key('monitoring-history-count'))), '7건 · 로그인 4회 · 연결 3회');
    expect(find.text('오늘 (12월 29일 (화))'), findsOneWidget);
    // Today is the last day there is.
    expect(
      t.widget<IconButton>(find.byKey(const Key('monitoring-next-day'))).onPressed,
      isNull,
    );
    expect(find.byKey(const Key('monitoring-today')), findsNothing);
    // What happened, from when to when, how long and how it ended.
    expect(find.text('디자인 VM · Windows 1.1.109 · 192.168.0.17'), findsOneWidget);
    expect(find.text('11:05 ~ 11:47'), findsOneWidget);
    expect(find.text('42분 · 사용자가 끊음'), findsOneWidget);
    expect(find.text('13:29 ~ 지금'), findsOneWidget);
    expect(find.text('1분 · 진행 중'), findsOneWidget);
    expect(find.text('07:55 ~ 08:25'), findsOneWidget);
    expect(find.text('30분 · 자동 로그아웃 · 추정'), findsOneWidget);
    // 사용자별, with how many each has.
    expect(textIn(who('*'), '7'), findsOneWidget);
    expect(textIn(who('kim'), '3'), findsOneWidget);
    expect(textIn(who('admin'), '2'), findsOneWidget);
    expect(textIn(who('lee'), '2'), findsOneWidget);
    await monitoringPicture(t, boundary, 'win-history-ko');

    await t.tap(who('kim'));
    await t.pumpAndSettle();
    expect(asked(api), 'events $usageToday $usageToday kim 1');
    expect(text(t, find.byKey(const Key('monitoring-history-count'))), '3건 · 로그인 1회 · 연결 2회');
    expect(find.text('13:29 ~ 지금'), findsNothing);
    // The others stay in the list with their counts.
    expect(textIn(who('lee'), '2'), findsOneWidget);
    await t.tap(who('*'));
    await t.pumpAndSettle();

    // A search by address, by desktop, by name: what is read is looked through.
    final calls = api.count('events');
    await t.enterText(find.byKey(const Key('monitoring-search')), '192.168');
    await t.pumpAndSettle();
    expect(text(t, find.byKey(const Key('monitoring-history-count'))), '3건');
    await t.enterText(find.byKey(const Key('monitoring-search')), '개발');
    await t.pumpAndSettle();
    expect(text(t, find.byKey(const Key('monitoring-history-count'))), '1건');
    await t.enterText(find.byKey(const Key('monitoring-search')), '없는사람');
    await t.pumpAndSettle();
    expect(text(t, find.byKey(const Key('monitoring-empty'))), '조건에 맞는 기록이 없어요.');
    await t.tap(find.byKey(const Key('monitoring-search-clear')));
    await t.pumpAndSettle();
    expect(text(t, find.byKey(const Key('monitoring-history-count'))), '7건 · 로그인 4회 · 연결 3회');
    // Only connections, only sign-ins.
    await t.tap(find.descendant(of: find.byKey(const Key('monitoring-kinds')), matching: find.text('연결')));
    await t.pumpAndSettle();
    expect(text(t, find.byKey(const Key('monitoring-history-count'))), '3건');
    await t.tap(find.descendant(of: find.byKey(const Key('monitoring-kinds')), matching: find.text('로그인')));
    await t.pumpAndSettle();
    expect(text(t, find.byKey(const Key('monitoring-history-count'))), '4건');
    expect(api.count('events'), calls);
    await done(t);
  });

  testWidgets('내역: another day by the arrows, the calendar and 오늘', (t) async {
    final api = await open(
      t,
      api: FakeUsage(
        days: {
          usageToday: todayEvents(),
          '2026-12-28': [
            connectionEvent(
              'kim',
              'pve-149',
              'TESTER',
              at(22, 10, day: 28),
              ended: at(1, 20),
              minutes: 190,
              reason: 'host_disconnected',
            ),
          ],
        },
      ),
    );
    await tab(t, 'history');
    await t.tap(find.byKey(const Key('monitoring-previous-day')));
    await t.pumpAndSettle();
    expect(asked(api), 'events 2026-12-28 2026-12-28 * 1');
    expect(find.text('12월 28일 (월)'), findsOneWidget);
    // One that ended on the next day says which day.
    expect(find.text('22:10 ~ 12월 29일 01:20'), findsOneWidget);
    expect(find.text('3시간 10분 · 데스크톱 연결 끊김'), findsOneWidget);
    await t.tap(find.byKey(const Key('monitoring-previous-day')));
    await t.pumpAndSettle();
    expect(find.text('12월 27일 (일)'), findsOneWidget);
    expect(text(t, find.byKey(const Key('monitoring-empty'))), '이날 시작한 로그인이나 연결이 없어요.');
    await t.tap(find.byKey(const Key('monitoring-next-day')));
    await t.pumpAndSettle();
    expect(find.text('12월 28일 (월)'), findsOneWidget);
    await t.tap(find.byKey(const Key('monitoring-today')));
    await t.pumpAndSettle();
    expect(find.text('오늘 (12월 29일 (화))'), findsOneWidget);
    expect(text(t, find.byKey(const Key('monitoring-history-count'))), '7건 · 로그인 4회 · 연결 3회');
    // The calendar: a day of the two years the records are kept.
    await t.tap(find.byKey(const Key('monitoring-day')));
    await t.pumpAndSettle();
    final picker = find.byType(DatePickerDialog);
    expect(picker, findsOneWidget);
    await t.tap(find.descendant(of: picker, matching: find.text('24')));
    await t.pumpAndSettle();
    await t.tap(
      find.descendant(
        of: picker,
        matching: find.text(MaterialLocalizations.of(t.element(picker)).okButtonLabel),
      ),
    );
    await t.pumpAndSettle();
    expect(find.text('12월 24일 (목)'), findsOneWidget);
    expect(asked(api), 'events 2026-12-24 2026-12-24 * 1');
    await done(t);
  });

  testWidgets('내역: a long day comes in pages, and 더 보기 reads the next', (t) async {
    final api = await open(t, api: FakeUsage(pageSize: 3));
    await tab(t, 'history');
    expect(text(t, find.byKey(const Key('monitoring-history-count'))), '3건 · 로그인 4회 · 연결 3회');
    final more = find.byKey(const Key('monitoring-more'));
    await t.ensureVisible(more);
    await t.pumpAndSettle();
    await t.tap(more);
    await t.pumpAndSettle();
    expect(asked(api), 'events $usageToday $usageToday * 2');
    expect(text(t, find.byKey(const Key('monitoring-history-count'))), '6건 · 로그인 4회 · 연결 3회');
    await t.ensureVisible(more);
    await t.pumpAndSettle();
    await t.tap(more);
    await t.pumpAndSettle();
    expect(text(t, find.byKey(const Key('monitoring-history-count'))), '7건 · 로그인 4회 · 연결 3회');
    expect(more, findsNothing);
    await done(t);
  });

  testWidgets('내역: a day with more records than are read says where it ends', (t) async {
    final api = FakeUsage(
      days: {
        usageToday: [for (var i = 0; i < 55; i++) loginEvent('kim', at(10, i))],
      },
      pageSize: 1,
    );
    await open(t, api: api);
    await tab(t, 'history');
    final capped = find.byKey(const Key('monitoring-history-capped'));
    final more = find.byKey(const Key('monitoring-more'));
    expect(capped, findsNothing);
    for (var i = 0; i < 60 && more.evaluate().isNotEmpty; i++) {
      await t.ensureVisible(more);
      await t.pumpAndSettle();
      await t.tap(more);
      await t.pumpAndSettle();
    }
    expect(more, findsNothing);
    expect(capped, findsOneWidget);
    expect(
      find.descendant(
        of: capped,
        matching: find.textContaining('50건까지만 보여요'),
      ),
      findsOneWidget,
    );
    await done(t);
  });

  // A search once looked only through the pages read so far: on a long day
  // "조건에 맞는 기록이 없어요" was said of somebody whose rows were on a
  // later page, with no 더 보기 under an empty list to read them.
  testWidgets('내역: a search looks through the whole day, not the first page', (t) async {
    final api = await open(t, api: FakeUsage(pageSize: 3));
    await tab(t, 'history');
    expect(api.count('events'), 1);
    // lee's two rows are the second and the seventh of the day.
    await t.enterText(find.byKey(const Key('monitoring-search')), 'lee');
    await t.pumpAndSettle();
    expect(api.count('events'), 3);
    expect(text(t, find.byKey(const Key('monitoring-history-count'))), '2건');
    expect(find.byKey(const Key('monitoring-more')), findsNothing);
    await done(t);
  });

  testWidgets('내역: one kind only reads the whole day as well', (t) async {
    final api = await open(t, api: FakeUsage(pageSize: 3));
    await tab(t, 'history');
    await t.tap(find.descendant(of: find.byKey(const Key('monitoring-kinds')), matching: find.text('연결')));
    await t.pumpAndSettle();
    expect(api.count('events'), 3);
    expect(text(t, find.byKey(const Key('monitoring-history-count'))), '3건');
    await done(t);
  });

  testWidgets('내역: nothing is called missing while the day is still read', (t) async {
    final api = await open(t, api: FakeUsage(pageSize: 3));
    await tab(t, 'history');
    api.eventsGate = Completer<void>();
    // The connection to TESTER is the fifth row of the day: on the second page.
    await t.enterText(find.byKey(const Key('monitoring-search')), 'TESTER');
    await t.pump();
    // The day's later pages are on their way: the wait, not "nothing fits".
    expect(find.byKey(const Key('monitoring-loading')), findsOneWidget);
    expect(find.text('조건에 맞는 기록이 없어요.'), findsNothing);
    api.eventsGate!.complete();
    api.eventsGate = null;
    await t.pumpAndSettle();
    expect(text(t, find.byKey(const Key('monitoring-history-count'))), '1건');
    await done(t);
  });

  testWidgets('통계: connected time per person and per desktop, and each one\'s days', (
    t,
  ) async {
    final api = await open(t);
    await tab(t, 'stats');
    expect(asked(api), 'summary 2026-12-23 $usageToday');
    expect(text(t, find.byKey(const Key('monitoring-period'))), '12월 23일 (수) ~ 12월 29일 (화)');
    expect(
      text(t, find.byKey(const Key('monitoring-stats-total'))),
      '모두 49시간 33분 · 연결 21회 · 로그인 28회',
    );
    expect(text(t, rankTime('kim')), '43시간 27분');
    expect(text(t, rankTime('admin')), '4시간 46분');
    expect(text(t, rankTime('lee')), '1시간 20분');
    expect(textIn(rank('kim'), '연결 7회 · 로그인 7회'), findsOneWidget);
    // The longest first.
    expect(t.getTopLeft(rank('kim')).dy, lessThan(t.getTopLeft(rank('admin')).dy));
    expect(t.getTopLeft(rank('admin')).dy, lessThan(t.getTopLeft(rank('lee')).dy));
    await monitoringPicture(t, boundary, 'win-stats-ko');
    // A row opens to its days.
    expect(detail('lee'), findsNothing);
    await t.tap(rank('lee'));
    await t.pumpAndSettle();
    expect(textIn(detail('lee'), '2일 / 7일'), findsOneWidget);
    expect(textIn(detail('lee'), '날짜별 연결 시간'), findsOneWidget);
    await monitoringPicture(t, boundary, 'win-stats-open-ko');
    await t.tap(rank('lee'));
    await t.pumpAndSettle();
    expect(detail('lee'), findsNothing);

    await t.tap(find.text('데스크톱별'));
    await t.pumpAndSettle();
    expect(text(t, find.byKey(const Key('monitoring-stats-total'))), '모두 49시간 33분 · 연결 11회');
    expect(text(t, rankTime('pve-149')), '44시간 47분');
    expect(textIn(rank('pve-149'), 'TESTER'), findsOneWidget);
    expect(textIn(rank('pve-149'), '연결 7회 · 2명'), findsOneWidget);
    expect(textIn(rank('pve-150'), '개발 VM'), findsOneWidget);
    await t.tap(rank('pve-149'));
    await t.pumpAndSettle();
    expect(textIn(detail('pve-149'), '누가 썼나'), findsOneWidget);
    expect(textIn(detail('pve-149'), 'kim'), findsOneWidget);
    expect(textIn(detail('pve-149'), '43시간 27분'), findsOneWidget);
    expect(textIn(detail('pve-149'), '1시간 20분'), findsOneWidget);
    await monitoringPicture(t, boundary, 'win-stats-desktop-ko');

    await t.tap(find.text('30일'));
    await t.pumpAndSettle();
    expect(asked(api), 'summary 2026-11-30 $usageToday');
    expect(text(t, find.byKey(const Key('monitoring-period'))), '11월 30일 (월) ~ 12월 29일 (화)');
    // One day has no days to compare.
    await t.tap(find.descendant(of: find.byKey(const Key('monitoring-range')), matching: find.text('오늘')));
    await t.pumpAndSettle();
    expect(asked(api), 'summary $usageToday $usageToday');
    expect(text(t, find.byKey(const Key('monitoring-period'))), '12월 29일 (화)');
    await t.tap(rank('pve-149'));
    await t.pumpAndSettle();
    expect(textIn(detail('pve-149'), '날짜별 연결 시간'), findsNothing);
    expect(textIn(detail('pve-149'), '누가 썼나'), findsOneWidget);
    await done(t);
  });

  testWidgets('통계: too many records and an empty period are said', (t) async {
    final api = FakeUsage()..summary = (days) => summaryAnswer(days, truncated: true);
    await open(t, api: api);
    await tab(t, 'stats');
    expect(find.textContaining('기록이 너무 많아 일부만 더했어요.'), findsOneWidget);
    api.summary = (days) => summaryAnswer(days)
      ..['users'] = []
      ..['desktops'] = [];
    await t.tap(find.text('30일'));
    await t.pumpAndSettle();
    expect(text(t, find.byKey(const Key('monitoring-empty'))), '이 기간에는 기록이 없어요.');
    await done(t);
  });

  group('when the server does not answer', () {
    testWidgets('an account that is no administrator is told so, without a retry', (
      t,
    ) async {
      final api = await open(
        t,
        api: FakeUsage()
          ..failure = const BrokerException('administrator_required', 403),
      );
      expect(text(t, find.byKey(const Key('monitoring-empty'))), '관리자 계정만 볼 수 있어요.');
      expect(text(t, status), '');
      expect(failureLine, findsNothing);
      expect(find.byKey(const Key('monitoring-retry')), findsNothing);
      expect(text(t, value('people')), '—');
      await t.pump(const Duration(seconds: 30));
      expect(api.calls, ['live']);
      await done(t);
    });

    testWidgets('a server before it says what to do', (t) async {
      await open(
        t,
        api: FakeUsage()..failure = const BrokerException('not_found', 404),
      );
      expect(text(t, find.byKey(const Key('monitoring-empty'))), '서버를 업데이트하면 볼 수 있어요.');
      expect(find.byKey(const Key('monitoring-retry')), findsNothing);
      await done(t);
    });

    testWidgets('no network: said, with 다시 시도, and what was read stays', (
      t,
    ) async {
      final api = await open(
        t,
        api: FakeUsage()..failure = const BrokerException('network_error'),
      );
      expect(text(t, find.byKey(const Key('monitoring-empty'))), '서버에 연결하지 못했어요.');
      expect(find.byKey(const Key('monitoring-retry')), findsOneWidget);
      api.failure = null;
      await t.tap(find.byKey(const Key('monitoring-retry')));
      await t.pumpAndSettle();
      expect(text(t, status), '13:30:07 기준');
      expect(person('kim'), findsOneWidget);
      // Later the server is away: the people read last stay on screen.
      await tab(t, 'history');
      api.failure = const BrokerException('server_restarting', 503);
      await t.pump(const Duration(seconds: 5));
      await t.pump();
      // One line says why; the time of what is shown stands still.
      expect(text(t, failureLine), '서버에 연결하지 못했어요.');
      expect(failureLine, findsOneWidget);
      expect(text(t, status), '13:30:07 기준');
      expect(text(t, find.byKey(const Key('monitoring-history-count'))), '7건 · 로그인 4회 · 연결 3회');
      await tab(t, 'now');
      expect(person('kim'), findsOneWidget);
      // A tab not read yet shows the failure and its retry.
      await tab(t, 'stats');
      expect(text(t, find.byKey(const Key('monitoring-empty'))), '서버에 연결하지 못했어요.');
      api.failure = null;
      await t.tap(find.byKey(const Key('monitoring-retry')));
      await t.pumpAndSettle();
      expect(rank('kim'), findsOneWidget);
      await t.pump(const Duration(seconds: 5));
      await t.pump();
      expect(failureLine, findsNothing);
      await done(t);
    });

    testWidgets('an administrator no longer: what was read goes off the screen', (
      t,
    ) async {
      final api = await open(t);
      await tab(t, 'history');
      expect(find.text('11:05 ~ 11:47'), findsOneWidget);
      api.failure = const BrokerException('administrator_required', 403);
      await t.pump(const Duration(seconds: 5));
      await t.pump();
      expect(text(t, find.byKey(const Key('monitoring-empty'))), '관리자 계정만 볼 수 있어요.');
      expect(find.text('11:05 ~ 11:47'), findsNothing);
      expect(find.byKey(const Key('monitoring-retry')), findsNothing);
      for (final name in ['stats', 'now']) {
        await tab(t, name);
        expect(text(t, find.byKey(const Key('monitoring-empty'))), '관리자 계정만 볼 수 있어요.');
        expect(person('kim'), findsNothing);
      }
      expect(text(t, value('people')), '—');
      // And it is not asked again.
      final reads = api.calls.length;
      await t.pump(const Duration(minutes: 1));
      expect(api.calls.length, reads);
      await done(t);
    });
  });

  group('a sign-in that ended', () {
    testWidgets('the window closes by itself within a second', (t) async {
      var signedIn = true;
      await open(t, current: () => signedIn);
      expect(window, findsOneWidget);
      await t.pump(const Duration(seconds: 3));
      expect(window, findsOneWidget);
      signedIn = false;
      await t.pump(const Duration(seconds: 1));
      await t.pumpAndSettle();
      expect(window, findsNothing);
      expect(find.text('kim'), findsNothing);
      await done(t);
    });

    testWidgets('the server\'s 401 closes it too', (t) async {
      final api = await open(t);
      expect(window, findsOneWidget);
      api.failure = const BrokerException('session_expired', 401);
      await t.pump(const Duration(seconds: 5));
      await t.pumpAndSettle();
      expect(window, findsNothing);
      await done(t);
    });

    testWidgets('X and Esc close it, and its reads stop', (t) async {
      final api = await open(t);
      await t.tap(find.byKey(const Key('monitoring-close')));
      await t.pumpAndSettle();
      expect(window, findsNothing);
      final reads = api.calls.length;
      await t.pump(const Duration(minutes: 1));
      expect(api.calls.length, reads);
      await done(t);
    });
  });

  for (final language in [AppLanguage.ko, AppLanguage.en]) {
    for (final (name, size, scale, mode) in const [
      ('wide', Size(1440, 900), 1.0, ThemeMode.light),
      ('wide-dark', Size(1440, 900), 1.0, ThemeMode.dark),
      ('small', Size(760, 560), 1.0, ThemeMode.light),
      ('narrow', Size(600, 720), 1.0, ThemeMode.dark),
      ('large-text', Size(1280, 800), 2.0, ThemeMode.light),
      ('small-large-text', Size(760, 560), 1.6, ThemeMode.light),
    ]) {
      testWidgets('every tab fits the window: $name, ${language.name}', (
        t,
      ) async {
        await AppLanguageController.instance.select(language);
        await open(t, size: size, scale: scale, mode: mode);
        final screen = Offset.zero & size;
        Future<void> look(String what) async {
          expect(t.takeException(), isNull, reason: what);
          await monitoringPicture(t, boundary, 'fit-$name-${language.name}-$what');
          // English has no Korean but the desktops' own names.
          if (language == AppLanguage.en) {
            expectNoHangul(t, '$name $what', allow: const {'개발 VM', '디자인 VM'});
          }
          for (final part in [
            // The title and its close button stay where they are; the rest
            // may have been scrolled where the window is short.
            find.byKey(const Key('monitoring-title')),
            find.byKey(const Key('monitoring-close')),
            if (what == 'now') ...[
              find.byKey(const Key('monitoring-tabs')),
              value('people'),
              value('connections'),
            ],
          ]) {
            final rect = t.getRect(part);
            expect(screen.contains(rect.topLeft), isTrue, reason: '$what $part $rect');
            expect(screen.contains(rect.bottomRight), isTrue, reason: '$what $part $rect');
          }
          // The four names above their numbers are whole.
          if (what != 'now') return;
          for (final tile in ['people', 'connected', 'logins', 'connections']) {
            final label = find.descendant(
              of: find.byKey(Key('monitoring-tile-$tile')),
              matching: find.byType(Text),
            ).first;
            final render = t.renderObject<RenderParagraph>(
              find.descendant(of: label, matching: find.byType(RichText)),
            );
            expect(render.didExceedMaxLines, isFalse, reason: '$what tile $tile');
          }
        }

        await look('now');
        await tab(t, 'history');
        await look('history');
        await tab(t, 'stats');
        // Where the whole window scrolls the row may be further down.
        await t.ensureVisible(rank('kim'));
        await t.pumpAndSettle();
        await t.tap(rank('kim'));
        await t.pumpAndSettle();
        expect(detail('kim'), findsOneWidget);
        await look('stats');
        await done(t);
      });
    }
  }

  group('the button on the first screen', () {
    final watches = <BothWatch>[];

    Future<UsageBroker> launcher(
      WidgetTester t,
      UsageBroker api, {
      Size size = const Size(1440, 900),
      double scale = 1,
    }) async {
      watches.clear();
      t.view.physicalSize = size;
      t.view.devicePixelRatio = 1;
      t.platformDispatcher.textScaleFactorTestValue = scale;
      addTearDown(t.view.reset);
      addTearDown(t.platformDispatcher.clearTextScaleFactorTestValue);
      await t.pumpWidget(
        RepaintBoundary(
          key: boundary,
          child: MultitapApp(
            api: api,
            serverOrigin: fixtureOrigin,
            loginMemory: TestLoginMemory(),
            desktopWatchFactory: (_, _) {
              watches.add(BothWatch());
              return watches.last;
            },
          ),
        ),
      );
      await t.pumpAndSettle();
      await t.enterText(find.byKey(const Key('sign-in-id')), 'admin');
      await t.enterText(find.byKey(const Key('sign-in-password')), 'secret-pass');
      await t.tap(find.byKey(const Key('login-submit')));
      await t.pumpAndSettle();
      return api;
    }

    final button = find.byKey(const Key('open-monitoring'));

    testWidgets('an administrator has it, by name, and it opens the window', (
      t,
    ) async {
      final api = await launcher(t, UsageBroker());
      expect(button, findsOneWidget);
      expect(find.descendant(of: button, matching: find.text('모니터링')), findsOneWidget);
      expect(api.usage.calls, isEmpty);
      await monitoringPicture(t, boundary, 'win-launcher-admin');
      await t.tap(button);
      await t.pumpAndSettle();
      expect(window, findsOneWidget);
      expect(api.usage.calls, ['live']);
      expect(person('kim'), findsOneWidget);
      // The one who looks is the account that signed in.
      expect(
        find.descendant(of: person('admin'), matching: find.byKey(const Key('monitoring-me'))),
        findsOneWidget,
      );
      await monitoringPicture(t, boundary, 'win-launcher-window');
      await t.tap(find.byKey(const Key('monitoring-close')));
      await t.pumpAndSettle();
      expect(window, findsNothing);
      expect(button, findsOneWidget);
      await done(t);
    });

    // The window at its smallest: 760 px outside, 746 inside.
    const smallest = Size(746, 560);

    testWidgets('the smallest window has it by name still', (t) async {
      await launcher(t, UsageBroker(), size: smallest);
      expect(find.descendant(of: button, matching: find.text('모니터링')), findsOneWidget);
      final rect = t.getRect(button);
      expect((Offset.zero & smallest).contains(rect.topLeft), isTrue);
      expect((Offset.zero & smallest).contains(rect.bottomRight), isTrue);
      expect(t.takeException(), isNull);
      await monitoringPicture(t, boundary, 'win-launcher-smallest');
      await done(t);
    });

    testWidgets('with no room for its name it is its mark alone, with its name as a tip', (
      t,
    ) async {
      // Windows' larger text in the smallest window.
      await launcher(t, UsageBroker(), size: smallest, scale: 1.3);
      expect(button, findsOneWidget);
      expect(find.descendant(of: button, matching: find.text('모니터링')), findsNothing);
      expect(t.widget<IconButton>(button).tooltip, '모니터링');
      final rect = t.getRect(button);
      expect((Offset.zero & smallest).contains(rect.topLeft), isTrue);
      expect((Offset.zero & smallest).contains(rect.bottomRight), isTrue);
      expect(t.takeException(), isNull);
      await monitoringPicture(t, boundary, 'win-launcher-narrow');
      await done(t);
    });

    testWidgets('a person has no such button', (t) async {
      final api = await launcher(t, UsageBroker(role: 'user'));
      expect(find.byKey(const Key('workspace-account')), findsOneWidget);
      expect(button, findsNothing);
      expect(api.usage.calls, isEmpty);
      await done(t);
    });

    testWidgets('an administrator of a server without it has no such button', (
      t,
    ) async {
      final api = await launcher(
        t,
        UsageBroker(usage: FakeUsage()..offered = false),
      );
      expect(find.byKey(const Key('workspace-account')), findsOneWidget);
      expect(button, findsNothing);
      expect(api.usage.calls, isEmpty);
      await done(t);
    });

    testWidgets('a sign-in ended by the server takes the window with it', (
      t,
    ) async {
      final api = await launcher(t, UsageBroker());
      await t.tap(button);
      await t.pumpAndSettle();
      expect(window, findsOneWidget);
      watches.last.end('pc_login_replaced');
      await t.pump();
      await t.pump(const Duration(seconds: 1));
      await t.pumpAndSettle();
      // The app says why; nothing of the window is left under that.
      expect(window, findsNothing);
      expect(person('kim'), findsNothing);
      await t.tap(find.byKey(const ValueKey('session-end-ack')));
      await t.pumpAndSettle();
      expect(find.byKey(const Key('login-submit')), findsOneWidget);
      expect(window, findsNothing);
      final reads = api.usage.calls.length;
      await t.pump(const Duration(seconds: 30));
      expect(api.usage.calls.length, reads);
      await done(t);
    });
  });
}
