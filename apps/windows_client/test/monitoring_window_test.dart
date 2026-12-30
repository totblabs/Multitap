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
import 'package:multitap_client/data/desktop_previews.dart';
import 'package:multitap_client/l10n/l10n.dart';
import 'package:multitap_client/models/desktop_machine.dart';
import 'package:multitap_client/ui/monitoring_charts.dart';
import 'package:multitap_client/ui/monitoring_motion.dart';
import 'package:multitap_client/ui/monitoring_window.dart';
import 'package:multitap_client/ui/themed_app.dart';

import 'auth_flow_test.dart' show TestLoginMemory, fixtureOrigin;
import 'desktop_preview_test.dart' show FakePreviews, captured, machine;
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
Finder connection(String id) => find.byKey(ValueKey('monitoring-connection-$id'));
Finder figures(String id) => find.byKey(ValueKey('monitoring-figures-$id'));
Finder running(String id) => find.byKey(ValueKey('monitoring-running-$id'));
Finder picture(String id) => find.byKey(ValueKey('monitoring-picture-$id'));
Finder lane(String account) => find.byKey(ValueKey('monitoring-lane-$account'));
Finder stat(String name) => find.byKey(Key('monitoring-stat-value-$name'));
Finder statNote(String name) => find.byKey(Key('monitoring-stat-note-$name'));
String text(WidgetTester t, Finder finder) => t.widget<Text>(finder).data!;

/// Brings [finder] on screen. A long tab ([page]: `now` or `stats`) builds
/// only what is near the part that shows, so what is further down is looked
/// for from the top.
Future<void> reach(WidgetTester t, Finder finder, String page) async {
  if (finder.evaluate().isEmpty) {
    final list = find
        .descendant(
          of: find.byKey(Key('monitoring-$page')),
          matching: find.byType(Scrollable),
        )
        .first;
    t.state<ScrollableState>(list).position.jumpTo(0);
    await t.pumpAndSettle();
    await t.scrollUntilVisible(finder, 120, scrollable: list, maxScrolls: 200);
  }
  await t.ensureVisible(finder);
  await t.pumpAndSettle();
}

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
    DesktopPreviewSource? previews,
    Iterable<DesktopMachine> Function()? machines,
    DateTime Function()? clock,
    Duration Function()? elapsed,
    // 크게 보기 when it opens; null: as it was left the last time.
    bool? large = false,
  }) async {
    final usage = api ?? FakeUsage();
    // The steady count of time goes as the test's clock does, unless a test
    // lets the two go apart.
    final steady =
        elapsed ?? () => (clock ?? usageNow)().difference(DateTime.utc(2026));
    t.view.devicePixelRatio = 1;
    t.view.physicalSize = size;
    t.platformDispatcher.textScaleFactorTestValue = scale;
    addTearDown(t.view.reset);
    addTearDown(t.platformDispatcher.clearTextScaleFactorTestValue);
    // MONITORING_CAPTURE_MODE=dark: the pictures for a person, in the dark look.
    final appearance = AppAppearance(
      mode: Platform.environment['MONITORING_CAPTURE_MODE'] == 'dark' ? ThemeMode.dark : mode,
    );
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
                      previews: previews,
                      machines: machines,
                      clock: clock ?? usageNow,
                      elapsed: steady,
                      large: large,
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
    final finder = find.byKey(Key('monitoring-tab-$name'));
    // Where the whole window scrolls the tabs may have left the screen.
    await t.ensureVisible(finder);
    await t.pumpAndSettle();
    await t.tap(finder);
    await t.pumpAndSettle();
  }

  Future<void> done(WidgetTester t) async {
    expect(t.takeException(), isNull);
    await t.pumpWidget(const SizedBox.shrink());
    await t.pump(const Duration(seconds: 1));
  }

  testWidgets('지금: a card per connected desktop, then who is signed in', (
    t,
  ) async {
    await open(t);
    expect(text(t, find.byKey(const Key('monitoring-title'))), '모니터링');
    expect(text(t, status), '13:30:07 기준');
    expect(text(t, value('people')), '3명');
    expect(text(t, value('connected')), '2개');
    expect(text(t, value('logins')), '7회');
    expect(text(t, value('connections')), '5회');
    // Today at once: two since 11:05.
    expect(text(t, find.byKey(const Key('monitoring-pulse-peak'))), '최고 2개 · 11:05');
    expect(find.text('접속 중인 데스크톱'), findsOneWidget);
    // The desktop, how its picture runs, who is on it from where, since when
    // and for how long (to the second).
    expect(textIn(connection('pve-149'), '접속 중'), findsOneWidget);
    expect(textIn(connection('pve-149'), 'TESTER'), findsOneWidget);
    expect(text(t, figures('pve-149')), '2560×1440 · 60fps · 8.4Mbps');
    expect(textIn(connection('pve-149'), 'kim'), findsOneWidget);
    expect(textIn(connection('pve-149'), 'Windows 1.1.109 · 192.168.0.17'), findsOneWidget);
    expect(textIn(connection('pve-149'), '08:45부터'), findsOneWidget);
    expect(text(t, running('pve-149')), '4:45:07');
    // A picture still being prepared says so and has no rate yet; whoever
    // looks is marked.
    expect(textIn(connection('pve-150'), '준비 중'), findsOneWidget);
    expect(textIn(connection('pve-150'), '개발 VM'), findsOneWidget);
    expect(textIn(connection('pve-150'), 'admin'), findsOneWidget);
    expect(textIn(connection('pve-150'), '나'), findsOneWidget);
    expect(textIn(connection('pve-149'), '나'), findsNothing);
    expect(figures('pve-150'), findsNothing);
    expect(text(t, running('pve-150')), '0:01:07');
    // Side by side where there is room; no pictures were asked for, so none.
    expect(t.getTopLeft(connection('pve-149')).dy, t.getTopLeft(connection('pve-150')).dy);
    expect(
      t.getTopLeft(connection('pve-149')).dx,
      lessThan(t.getTopLeft(connection('pve-150')).dx),
    );
    expect(picture('pve-149'), findsNothing);
    await monitoringPicture(t, boundary, 'win-now-ko');

    // Under them everyone who is signed in: the connected first, the longest
    // on top, each with the apps they are signed in from.
    await reach(t, person('lee'), 'now');
    expect(find.text('로그인한 사람'), findsOneWidget);
    final tops = [for (final name in ['kim', 'admin', 'lee']) t.getTopLeft(person(name)).dy];
    expect(tops, orderedEquals([...tops]..sort()));
    expect(textIn(person('kim'), '접속 중'), findsOneWidget);
    expect(
      t.getRect(person('kim')).right - t.getRect(textIn(person('kim'), '접속 중')).right,
      lessThan(16),
    );
    expect(textIn(person('kim'), 'Windows 1.1.108 · 192.168.0.17'), findsOneWidget);
    expect(textIn(person('kim'), '08:40부터'), findsOneWidget);
    expect(textIn(person('kim'), '4시간 50분'), findsOneWidget);
    // What they are connected to is on the cards above, not said twice.
    expect(textIn(person('kim'), 'TESTER'), findsNothing);
    expect(
      find.descendant(of: person('admin'), matching: find.byKey(const Key('monitoring-me'))),
      findsOneWidget,
    );
    expect(find.byKey(const Key('monitoring-me')), findsOneWidget);
    expect(textIn(person('admin'), 'Android 1.1.73 · 10.0.0.21'), findsOneWidget);
    expect(textIn(person('admin'), '40분'), findsOneWidget);
    expect(textIn(person('lee'), '로그인 중'), findsOneWidget);
    expect(textIn(person('lee'), '20분'), findsOneWidget);
    // Read aloud, each card is one name: a person's begins with the account
    // (not with the letter in its round mark), a desktop's holds all it says.
    final reader = t.ensureSemantics();
    for (final name in ['kim', 'admin', 'lee']) {
      final read = t.getSemantics(person(name)).label;
      expect(read.split('\n').first.trim().length, greaterThan(1), reason: read);
    }
    await reach(t, connection('pve-149'), 'now');
    final card = t.getSemantics(connection('pve-149')).label;
    // (The length that runs by the second is for the eye alone.)
    expect(card, isNot(contains('4:45:07')));
    for (final part in [
      '접속 중',
      'TESTER',
      '2560×1440 · 60fps · 8.4Mbps',
      'kim',
      'Windows 1.1.109 · 192.168.0.17',
      '08:45부터',
    ]) {
      expect(card, contains(part));
    }
    expect(t.getSemantics(connection('pve-150')).label, isNot(contains('kim')));
    // The four numbers and their time stay one name beside the list.
    final strip = t.getSemantics(value('people')).label;
    for (final part in ['3명', '2개', '7회', '5회']) {
      expect(strip, contains(part));
    }
    reader.dispose();
    await done(t);
  });

  testWidgets('지금 in English', (t) async {
    await AppLanguageController.instance.select(AppLanguage.en);
    await open(t);
    expect(text(t, find.byKey(const Key('monitoring-title'))), 'Monitoring');
    expect(text(t, status), 'As of 13:30:07');
    expect(text(t, value('people')), '3');
    expect(text(t, find.byKey(const Key('monitoring-pulse-peak'))), 'Peak 2 · 11:05');
    expect(find.text('At once today'), findsOneWidget);
    expect(find.text('Desktops in use'), findsOneWidget);
    expect(textIn(connection('pve-149'), 'Connected'), findsOneWidget);
    expect(textIn(connection('pve-149'), 'Since 08:45'), findsOneWidget);
    expect(textIn(connection('pve-150'), 'Preparing'), findsOneWidget);
    expect(textIn(connection('pve-150'), 'You'), findsOneWidget);
    await monitoringPicture(t, boundary, 'win-now-en');
    await reach(t, person('lee'), 'now');
    expect(find.text('People'), findsOneWidget);
    expect(textIn(person('kim'), 'Connected'), findsOneWidget);
    expect(textIn(person('kim'), 'Since 08:40'), findsOneWidget);
    expect(textIn(person('kim'), '4 h 50 min'), findsOneWidget);
    expect(textIn(person('lee'), 'Signed in'), findsOneWidget);
    await done(t);
  });

  testWidgets('read aloud in English: the names a device test looks for', (t) async {
    // tools/windows-app-qa/monitoring.ps1 and tools/android-device-qa/run.mjs read
    // the window as a screen reader does and look for these parts in one name.
    await AppLanguageController.instance.select(AppLanguage.en);
    final api = FakeUsage()
      ..earlier = (days) => summaryAnswer(days)
        ..['totals'] = (rankRow(minutes: List.filled(days, 0))..remove('account'))
        ..['users'] = <Object>[];
    await open(t, api: api);
    final reader = t.ensureSemantics();
    List<String> names() => [
      for (final node in find.semantics.byPredicate((node) => node.label.isNotEmpty).evaluate())
        node.label,
    ];
    String one(List<Pattern> parts) => names().firstWhere(
      (name) => parts.every((part) => name.contains(part)),
      orElse: () => fail('no name holds $parts among\n${names().join('\n---\n')}'),
    );
    // A desktop's card: how the picture runs, who, from where, since when.
    // The length that runs by the second is not in it: a name that changes
    // every second is never read to its end (uiautomator gives up on it).
    final card = one([
      'Connected',
      'TESTER',
      RegExp(r'\d{3,4}×\d{3,4} · [1-9]\d*fps · \d+(\.\d)?(Mbps|kbps)'),
      'kim',
      RegExp(r'Windows \d+\.\d+\.\d+ · 192\.168\.0\.17'),
      RegExp(r'Since \d\d:\d\d'),
    ]);
    expect(card, isNot(contains(RegExp(r'\d:\d\d:\d\d'))));
    expect(text(t, running('pve-149')), '4:45:07');
    one(['At once today', RegExp(r'Peak [1-9]\d* · \d\d:\d\d')]);
    one(['Signed in now', 'Connected now', 'Sign-ins today', 'Connections today', 'As of 13:30:07']);

    // The day as lines: how many people, and each mark in words.
    await tab(t, 'history');
    await t.tap(
      find.descendant(
        of: find.byKey(const Key('monitoring-history-view')),
        matching: find.text('Timeline'),
      ),
    );
    await t.pumpAndSettle();
    one([RegExp(r'^3 people · .+ in total$')]);
    one([RegExp(r'^kim · TESTER · \d\d:\d\d ~ Now · .+ · Ongoing')]);
    one([RegExp(r'^admin · Sign-in · \d\d:\d\d ~ Now · .+ · Ongoing')]);
    // One person is "1 person".
    await t.enterText(find.byKey(const Key('monitoring-search')), 'TESTER');
    await t.pumpAndSettle();
    one([RegExp(r'^1 person · .+ in total$')]);

    // The period in four numbers, against a period before with nothing in it.
    await tab(t, 'stats');
    one([
      'Time connected',
      RegExp(r'Connections\s+[1-9]'),
      RegExp(r'People\s+\d'),
      RegExp(r'Peak at once\s+[1-9]'),
      RegExp(r'None in the prior \d+ days'),
    ]);
    one([RegExp(r'Busiest: \w+ \d{1,2}:00')]);
    one([RegExp(r'Total .+ · Connections [1-9]\d* · Sign-ins [1-9]')]);
    reader.dispose();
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
    await t.pumpAndSettle();
    expect(text(t, status), '13:30:12 기준');
    expect(text(t, value('people')), '1명');
    expect(text(t, value('connected')), '0개');
    expect(text(t, value('logins')), '8회');
    // Nobody is connected: no cards, and their place says so.
    expect(find.byKey(const Key('monitoring-wall')), findsNothing);
    expect(find.text('접속 중인 데스크톱'), findsOneWidget);
    expect(
      text(t, find.byKey(const Key('monitoring-wall-empty'))),
      '지금 접속 중인 데스크톱이 없어요.',
    );
    expect(person('lee'), findsNothing);
    expect(textIn(person('kim'), '로그인 중'), findsOneWidget);
    // 새로고침 asks at once.
    final before = api.count('live');
    await t.tap(find.byKey(const Key('monitoring-refresh')));
    await t.pumpAndSettle();
    expect(api.count('live'), before + 1);
    await done(t);
  });

  testWidgets('지금: a connection\'s time runs by the second, its rate follows the Host', (
    t,
  ) async {
    // The server answered at 13:30:07 by its own clock; this device's says
    // 13:30:00. The length is counted by the server's word, and this
    // device's clock only measures how long ago the answer came.
    var now = usageNow();
    final api = await open(t, clock: () => now);
    expect(text(t, running('pve-149')), '4:45:07');
    now = now.add(const Duration(seconds: 1));
    await t.pump(const Duration(seconds: 1));
    expect(text(t, running('pve-149')), '4:45:08');
    expect(text(t, running('pve-150')), '0:01:08');
    now = now.add(const Duration(seconds: 2));
    await t.pump(const Duration(seconds: 2));
    expect(text(t, running('pve-149')), '4:45:10');
    // The Host says another rate, then nothing for a while, then two screens.
    api.live = () => liveAnswer(
      connections: [
        connectionRow(
          'kim',
          'pve-149',
          'TESTER',
          at(8, 45),
          screens: [
            [1920, 1080],
          ],
          fps: 29.6,
          kbps: 640,
        ),
      ],
    );
    now = now.add(const Duration(seconds: 2));
    await t.pump(const Duration(seconds: 2));
    await t.pump();
    expect(text(t, figures('pve-149')), '1920×1080 · 30fps · 640kbps');
    expect(connection('pve-150'), findsNothing);
    api.live = () => liveAnswer(
      connections: [
        connectionRow(
          'kim',
          'pve-149',
          'TESTER',
          at(8, 45),
          screens: [
            [1920, 1080],
          ],
        ),
      ],
    );
    await t.pump(const Duration(seconds: 5));
    await t.pump();
    expect(text(t, figures('pve-149')), '1920×1080');
    api.live = () => liveAnswer(
      connections: [
        connectionRow(
          'kim',
          'pve-149',
          'TESTER',
          at(8, 45),
          screens: [
            [2560, 1440],
            [1920, 1080],
          ],
          fps: 120,
          kbps: 31250,
        ),
      ],
    );
    await t.pump(const Duration(seconds: 5));
    await t.pump();
    expect(text(t, figures('pve-149')), '화면 2개 · 120fps · 31.3Mbps');
    await done(t);
  });

  testWidgets('지금: a device clock that is off does not change a length', (t) async {
    // Fifteen seconds fast.
    await open(t, clock: () => usageNow().add(const Duration(seconds: 15)));
    expect(text(t, running('pve-149')), '4:45:07');
    expect(text(t, running('pve-150')), '0:01:07');
    await done(t);
  });

  testWidgets('지금: a clock that an answer sets anew does not move a length', (t) async {
    // The app's clock follows the server's answers (it is set forward ten
    // seconds here); a length is measured by the steady count alone.
    var wall = usageNow(), steady = Duration.zero;
    await open(t, clock: () => wall, elapsed: () => steady);
    expect(text(t, running('pve-149')), '4:45:07');
    wall = wall.add(const Duration(seconds: 11));
    steady += const Duration(seconds: 1);
    await t.pump(const Duration(seconds: 1));
    expect(text(t, running('pve-149')), '4:45:08');
    wall = wall.subtract(const Duration(seconds: 9));
    steady += const Duration(seconds: 1);
    await t.pump(const Duration(seconds: 1));
    expect(text(t, running('pve-149')), '4:45:09');
    await done(t);
  });

  testWidgets('a server in another time zone: said on every tab, and the hours of a day are this device\'s', (
    t,
  ) async {
    // The server is nine hours behind this device: its day begins at nine
    // in the morning here.
    final offset = usageNow().timeZoneOffset.inMinutes - 540;
    Map<String, dynamic> there(Map<String, dynamic> answer) => {
      ...answer,
      'timeZone': 'Etc/Test',
      'utcOffsetMinutes': offset,
    };
    final start = DateTime(2026, 12, 29, 9), end = DateTime(2026, 12, 30, 9);
    final api = FakeUsage()
      ..live = (() => there(liveAnswer()))
      ..timeline = ((day) => there({
        ...timelineAnswer(day),
        'start': start.toUtc().toIso8601String(),
        'end': end.toUtc().toIso8601String(),
      }));
    await open(t, api: api);
    final note = find.byKey(const Key('monitoring-zone-note'));
    expect(text(t, note), '날짜는 서버 시간대(Etc/Test) 기준이에요.');
    // Under the chart of today: 12, 18, 0 and 6 by this device's clock, at
    // an eighth of the day and every quarter from there.
    final chart = t.widget<UsageAtOnce>(find.byType(UsageAtOnce));
    expect(chart.hours, [(.125, 12), (.375, 18), (.625, 0), (.875, 6)]);
    await tab(t, 'history');
    expect(text(t, note), '날짜는 서버 시간대(Etc/Test) 기준이에요.');
    await t.tap(
      find.descendant(
        of: find.byKey(const Key('monitoring-history-view')),
        matching: find.text('타임라인'),
      ),
    );
    await t.pumpAndSettle();
    expect(t.widget<UsageTimelineAxis>(find.byType(UsageTimelineAxis)).hours, chart.hours);
    expect(
      t.widgetList<UsageTimelineTrack>(find.byType(UsageTimelineTrack)).map((track) => track.hours).toSet(),
      {chart.hours},
    );
    await tab(t, 'stats');
    expect(text(t, note), '날짜와 요일·시간별 표는 서버 시간대(Etc/Test) 기준이에요.');
    await done(t);
  });

  test('the hours of a day in this device\'s own time zone are 0, 6, 12, 18 and 24', () {
    expect(usageDayHours(DateTime(2026, 12, 29), DateTime(2026, 12, 30)), usagePlainDayHours);
    // A day that is no day gives none.
    expect(usageDayHours(DateTime(2026, 12, 29), DateTime(2026, 12, 29)), isEmpty);
    // A day that begins at half past three here: 6, 12, 18 and 0.
    final hours = usageDayHours(DateTime(2026, 12, 29, 3, 30), DateTime(2026, 12, 30, 3, 30));
    expect([for (final (_, hour) in hours) hour], [6, 12, 18, 0]);
    expect(hours.first.$1, closeTo(2.5 / 24, 1e-9));
    expect(hours.last.$1, closeTo(20.5 / 24, 1e-9));
  });

  testWidgets('지금: the desktop\'s screen on its card, for whoever has pictures on', (
    t,
  ) async {
    var now = usageNow();
    final previews = FakePreviews()
      ..offeredIds.addAll(['pve-149', 'pve-150', 'pve-151'])
      ..answers['pve-149'] = captured()
      ..answers['pve-150'] = {'protocol': desktopPreviewProtocol, 'state': 'locked'}
      ..answers['pve-151'] = captured();
    final machines = [machine('pve-149'), machine('pve-150'), machine('pve-151')];
    final api = await open(
      t,
      previews: previews,
      machines: () => machines,
      clock: () => now,
    );
    // Only the desktops somebody is connected to are asked.
    expect(previews.reads.toSet(), {'pve-149', 'pve-150'});
    expect(picture('pve-149'), findsOneWidget);
    // A locked screen has no picture: the card says why.
    expect(picture('pve-150'), findsNothing);
    expect(textIn(connection('pve-150'), '잠겨 있어요'), findsOneWidget);
    // The marks lie on the picture; the words stay under it.
    final shot = t.getRect(picture('pve-149'));
    expect(shot.contains(t.getCenter(running('pve-149'))), isTrue);
    expect(t.getRect(figures('pve-149')).top, greaterThanOrEqualTo(shot.bottom));
    await monitoringPicture(t, boundary, 'win-now-pictures-ko');
    // Behind another tab nothing is asked; back on 지금 it is asked again.
    await tab(t, 'history');
    final asked = previews.reads.length;
    now = now.add(const Duration(seconds: 65));
    await t.pump(const Duration(seconds: 65));
    expect(previews.reads.length, asked);
    await tab(t, 'now');
    expect(previews.reads.length, greaterThan(asked));
    // While it is shown: again about every half minute.
    final shown = previews.reads.length;
    now = now.add(const Duration(seconds: 31));
    await t.pump(const Duration(seconds: 31));
    await t.pump();
    expect(previews.reads.length, greaterThan(shown));
    expect(previews.reads.toSet(), {'pve-149', 'pve-150'});
    // A desktop nobody is connected to any more loses its card and is not
    // asked again.
    api.live = () => liveAnswer(
      connections: [connectionRow('admin', 'pve-150', '개발 VM', at(13, 29))],
    );
    await t.pump(const Duration(seconds: 5));
    await t.pump();
    expect(connection('pve-149'), findsNothing);
    previews.reads.clear();
    now = now.add(const Duration(seconds: 31));
    await t.pump(const Duration(seconds: 31));
    await t.pump();
    expect(previews.reads.toSet(), {'pve-150'});
    await done(t);
    // Closed: nothing more is asked.
    previews.reads.clear();
    await t.pump(const Duration(minutes: 2));
    expect(previews.reads, isEmpty);
  });

  testWidgets('지금: few desktops share the row, one alone lies across it', (t) async {
    final previews = FakePreviews()
      ..offeredIds.addAll(['pve-149', 'pve-150'])
      ..answers['pve-149'] = captured()
      ..answers['pve-150'] = captured();
    final machines = [machine('pve-149'), machine('pve-150')];
    final api = await open(t, previews: previews, machines: () => machines);
    // Two desktops: half of the row each.
    final wall = t.getRect(find.byKey(const Key('monitoring-wall')));
    final first = t.getRect(connection('pve-149'));
    final second = t.getRect(connection('pve-150'));
    expect(first.top, second.top);
    expect(first.left, closeTo(wall.left, 2));
    expect(first.width, closeTo((wall.width - 10) / 2, 2));
    expect(second.right, closeTo(wall.right, 2));
    // One alone: across the row, its screen at the left and the rest beside
    // it, the running length large.
    api.live = () => liveAnswer(
      connections: [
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
      ],
    );
    await t.pump(const Duration(seconds: 5));
    await t.pumpAndSettle();
    final alone = t.getRect(connection('pve-149'));
    expect(alone.width, closeTo(wall.width, 3));
    final shot = t.getRect(picture('pve-149'));
    expect(shot.left, closeTo(alone.left, 2));
    expect(shot.width, greaterThan(400));
    expect(t.getRect(figures('pve-149')).left, greaterThan(shot.right));
    expect(t.getRect(running('pve-149')).left, greaterThan(shot.right));
    expect(text(t, running('pve-149')), '4:45:07');
    expect(t.widget<Text>(running('pve-149')).style!.fontSize, 28);
    expect(textIn(connection('pve-149'), '08:45부터'), findsOneWidget);
    await monitoringPicture(t, boundary, 'win-now-one-ko');
    // Nobody: the cards' place says so, and the people stay under it.
    api.live = () => liveAnswer(connections: []);
    await t.pump(const Duration(seconds: 5));
    await t.pumpAndSettle();
    expect(connection('pve-149'), findsNothing);
    expect(find.byKey(const Key('monitoring-wall-empty')), findsOneWidget);
    expect(person('kim'), findsOneWidget);
    await monitoringPicture(t, boundary, 'win-now-none-ko');
    await done(t);
  });

  testWidgets('지금: one desktop alone without pictures is a card of half the row', (t) async {
    final api = FakeUsage()
      ..live = () => liveAnswer(
        connections: [connectionRow('kim', 'pve-149', 'TESTER', at(8, 45))],
      );
    await open(t, api: api);
    final wall = t.getRect(find.byKey(const Key('monitoring-wall')));
    expect(t.getRect(connection('pve-149')).width, closeTo((wall.width - 10) / 2, 2));
    await done(t);
  });

  testWidgets('지금: the rate of the last answers is a small line on the card', (t) async {
    final api = await open(t);
    final line = find.byKey(const ValueKey('monitoring-rate-pve-149'));
    Map<String, dynamic> answer(int second, {double? fps, int? kbps}) => liveAnswer(
      checkedAt: at(13, 30, second: second),
      connections: [
        connectionRow(
          'kim',
          'pve-149',
          'TESTER',
          at(8, 45),
          screens: [
            [2560, 1440],
          ],
          fps: fps,
          kbps: kbps,
        ),
      ],
    );
    // One answer is no line yet.
    expect(line, findsNothing);
    api.live = () => answer(12, fps: 60, kbps: 9100);
    await t.pump(const Duration(seconds: 5));
    await t.pumpAndSettle();
    expect(t.widget<UsageSparkline>(line).values, [8400, 9100]);
    // It stands beside the figures, on their line.
    expect(t.getRect(line).left, greaterThan(t.getRect(figures('pve-149')).right));
    expect(
      t.getRect(line).center.dy,
      closeTo(t.getRect(figures('pve-149')).center.dy, 4),
    );
    // A Host that says nothing for a while adds nothing.
    api.live = () => answer(17);
    await t.pump(const Duration(seconds: 5));
    await t.pumpAndSettle();
    expect(text(t, figures('pve-149')), '2560×1440');
    expect(t.widget<UsageSparkline>(line).values, [8400, 9100]);
    // No more than the last three minutes are kept.
    for (var i = 0; i < 40; i++) {
      api.live = () => answer(20, fps: 60, kbps: 5000 + i);
      await t.pump(const Duration(seconds: 5));
    }
    await t.pumpAndSettle();
    expect(t.widget<UsageSparkline>(line).values.length, 36);
    expect(t.widget<UsageSparkline>(line).values.last, 5039);
    // A connection that ended and came back begins anew.
    api.live = () => liveAnswer(connections: []);
    await t.pump(const Duration(seconds: 5));
    await t.pumpAndSettle();
    expect(line, findsNothing);
    api.live = () => answer(30, fps: 60, kbps: 7000);
    await t.pump(const Duration(seconds: 5));
    await t.pumpAndSettle();
    expect(connection('pve-149'), findsOneWidget);
    expect(line, findsNothing);
    await done(t);
  });

  testWidgets('크게 보기: the window takes the whole of the app\'s own, and opens so the next time', (
    t,
  ) async {
    addTearDown(() => MonitoringWindow.largeLast = false);
    await open(t, large: null);
    final close = find.byKey(const Key('monitoring-close'));
    final title = find.byKey(const Key('monitoring-title'));
    final large = find.byKey(const Key('monitoring-large'));
    expect(t.getRect(close).right, lessThan(1180));
    expect(t.getRect(title).top, greaterThan(24));
    expect(t.widget<IconButton>(large).tooltip, '크게 보기');
    await t.tap(large);
    // On its way the window is between the two sizes.
    await t.pump();
    await t.pump(const Duration(milliseconds: 100));
    expect(t.getRect(close).right, inExclusiveRange(1160, 1270));
    await t.pumpAndSettle();
    expect(t.getRect(close).right, greaterThan(1250));
    expect(t.getRect(title).left, lessThan(100));
    expect(t.getRect(title).top, lessThan(40));
    expect(t.widget<IconButton>(large).tooltip, '작게 보기');
    // 1280 wide has room for the board.
    expect(find.byKey(const Key('monitoring-board')), findsOneWidget);
    expect(person('kim'), findsOneWidget);
    await monitoringPicture(t, boundary, 'win-large-1280-ko');
    // Closed and opened again: as it was left.
    await t.tap(close);
    await t.pumpAndSettle();
    expect(window, findsNothing);
    await t.tap(find.byKey(const Key('open')));
    await t.pumpAndSettle();
    expect(t.getRect(close).right, greaterThan(1250));
    await t.tap(large);
    await t.pumpAndSettle();
    expect(t.getRect(close).right, lessThan(1180));
    expect(t.widget<IconButton>(large).tooltip, '크게 보기');
    await done(t);
  });

  testWidgets('크게 보기 in a wide window: the desktops, the people and what happened today side by side', (
    t,
  ) async {
    final previews = FakePreviews()
      ..offeredIds.addAll(['pve-149', 'pve-150', 'pve-151'])
      ..answers['pve-149'] = captured()
      ..answers['pve-150'] = captured()
      ..answers['pve-151'] = captured();
    final machines = [machine('pve-149'), machine('pve-150'), machine('pve-151')];
    final api = await open(
      t,
      size: const Size(1600, 900),
      large: true,
      previews: previews,
      machines: () => machines,
    );
    expect(find.byKey(const Key('monitoring-board')), findsOneWidget);
    // The people stand beside the cards, not under them, and nothing of the
    // board has to be scrolled to.
    final wall = t.getRect(find.byKey(const Key('monitoring-wall')));
    expect(t.getRect(person('kim')).left, greaterThan(wall.right));
    expect(t.getRect(person('kim')).top, lessThan(300));
    // What happened today, the newest first: who, and what in a few words.
    final feed = find.byKey(const Key('monitoring-feed'));
    expect(find.text('오늘 있었던 일'), findsOneWidget);
    expect(t.getRect(feed).left, greaterThan(wall.right));
    double top(String words) => t.getRect(textIn(feed, words).first).top;
    expect(textIn(feed, '개발 VM 연결'), findsOneWidget);
    expect(textIn(feed, '디자인 VM 연결 끝 · 42분'), findsOneWidget);
    expect(textIn(feed, '디자인 VM 연결'), findsOneWidget);
    expect(textIn(feed, 'TESTER 연결'), findsOneWidget);
    // Nine things happened today (the list builds what is near the screen).
    expect(t.widget<ListView>(feed).semanticChildCount, 9);
    expect(textIn(feed, '로그인 · Android'), findsOneWidget);
    expect(textIn(feed, '로그인 · Windows'), findsNWidgets(2));
    expect(top('개발 VM 연결'), lessThan(top('로그인 · Android')));
    expect(top('로그인 · Android'), lessThan(top('디자인 VM 연결 끝 · 42분')));
    expect(top('디자인 VM 연결 끝 · 42분'), lessThan(top('디자인 VM 연결')));
    expect(top('디자인 VM 연결'), lessThan(top('TESTER 연결')));
    expect(textIn(feed, '13:29'), findsOneWidget);
    expect(textIn(feed, '11:47'), findsOneWidget);
    await monitoringPicture(t, boundary, 'win-board-ko');
    // Further down: how the first sign-in of the day ended.
    final feedList = find.descendant(of: feed, matching: find.byType(Scrollable)).first;
    await t.scrollUntilVisible(textIn(feed, '08:25'), 60, scrollable: feedList);
    await t.pumpAndSettle();
    expect(textIn(feed, '자동 로그아웃'), findsOneWidget);
    expect(top('TESTER 연결'), lessThan(top('자동 로그아웃')));
    t.state<ScrollableState>(feedList).position.jumpTo(0);
    await t.pumpAndSettle();
    // Somebody connects: today's line and what happened are read at once,
    // not at their next half minute.
    final before = api.count('timeline');
    api.days[usageToday] = [
      connectionEvent('lee', 'pve-151', '디자인 VM', at(13, 30), live: true, minutes: 0),
      ...todayEvents(),
    ];
    api.live = () => liveAnswer(
      checkedAt: at(13, 30, second: 12),
      todayConnections: 6,
      connections: [
        connectionRow('kim', 'pve-149', 'TESTER', at(8, 45)),
        connectionRow('admin', 'pve-150', '개발 VM', at(13, 29)),
        connectionRow('lee', 'pve-151', '디자인 VM', at(13, 30)),
      ],
    );
    await t.pump(const Duration(seconds: 5));
    await t.pumpAndSettle();
    expect(api.count('timeline'), before + 1);
    expect(textIn(feed, '디자인 VM 연결'), findsNWidgets(2));
    expect(top('디자인 VM 연결'), lessThan(top('개발 VM 연결')));
    expect(connection('pve-151'), findsOneWidget);
    // The other tabs take the room as well.
    await tab(t, 'stats');
    expect(t.getRect(find.byKey(const Key('monitoring-heat'))).right, greaterThan(1500));
    await monitoringPicture(t, boundary, 'win-board-stats-ko');
    await tab(t, 'history');
    await monitoringPicture(t, boundary, 'win-board-history-ko');
    // 작게 보기: the window again, 지금 in one column.
    await tab(t, 'now');
    await t.tap(find.byKey(const Key('monitoring-large')));
    await t.pumpAndSettle();
    expect(find.byKey(const Key('monitoring-board')), findsNothing);
    expect(find.byKey(const Key('monitoring-feed')), findsNothing);
    await done(t);
  });

  testWidgets('크게 보기 on a day with nothing: every part says so in its own room', (t) async {
    final api = FakeUsage(days: {usageToday: []})
      ..live = () => liveAnswer(logins: [], connections: [], todayLogins: 0, todayConnections: 0);
    await open(t, api: api, size: const Size(1600, 900), large: true);
    expect(find.byKey(const Key('monitoring-board')), findsOneWidget);
    expect(text(t, find.byKey(const Key('monitoring-wall-empty'))), '지금 접속 중인 데스크톱이 없어요.');
    expect(text(t, find.byKey(const Key('monitoring-feed-empty'))), '오늘은 아직 아무 일도 없어요.');
    expect(text(t, find.byKey(const Key('monitoring-empty'))), '지금 로그인한 사람이 없어요.');
    await monitoringPicture(t, boundary, 'win-board-empty-ko');
    await done(t);
  });

  testWidgets('크게 보기 with a server before 1.2.124: the window grows, the three parts do not come', (
    t,
  ) async {
    final api = await open(
      t,
      api: FakeUsage()..level = 1,
      size: const Size(1600, 900),
      large: true,
    );
    // That server has no line of today: nothing would ever fill the third
    // part, so the window keeps its one column.
    expect(t.getRect(find.byKey(const Key('monitoring-close'))).right, greaterThan(1550));
    expect(find.byKey(const Key('monitoring-board')), findsNothing);
    expect(find.byKey(const Key('monitoring-feed')), findsNothing);
    expect(find.byKey(const Key('monitoring-feed-empty')), findsNothing);
    expect(find.byKey(const Key('monitoring-loading')), findsNothing);
    expect(api.count('timeline'), 0);
    expect(textIn(connection('pve-149'), 'TESTER'), findsOneWidget);
    expect(person('kim'), findsOneWidget);
    await monitoringPicture(t, boundary, 'win-large-level1-ko');
    await done(t);
  });

  testWidgets('a row comes in with its list; one scrolled to later is simply there', (
    t,
  ) async {
    final api = FakeUsage(
      days: {
        usageToday: [for (var i = 0; i < 40; i++) loginEvent('kim', at(10, i))],
      },
    );
    await open(t, api: api, size: const Size(760, 560));
    Finder moving(int row) => find.descendant(
      of: find.byKey(ValueKey('enter-event-$row')),
      matching: find.byType(Opacity),
    );
    await t.tap(find.byKey(const Key('monitoring-tab-history')));
    for (var i = 0; i < 20 && find.byKey(const ValueKey('enter-event-2')).evaluate().isEmpty; i++) {
      await t.pump(const Duration(milliseconds: 16));
    }
    // The list is new: its rows are on their way in, one after another.
    expect(moving(2), findsOneWidget);
    await t.pumpAndSettle();
    expect(moving(2), findsNothing);
    final built = find.byType(UsageEnter).evaluate().length;
    // Further down: rows that were not built before. They do not wait and
    // fade in under the hand.
    await t.drag(find.byKey(const ValueKey('enter-event-2')), const Offset(0, -420));
    await t.pump();
    final later = [
      for (var row = 0; row < 40; row++)
        if (find.byKey(ValueKey('enter-event-$row')).evaluate().isNotEmpty) row,
    ];
    expect(later.last, greaterThan(built - 1), reason: 'no new row was built: $later');
    expect(later.last, lessThan(14), reason: 'the rows meant are those below 14: $later');
    for (final row in later) {
      expect(moving(row), findsNothing, reason: 'row $row');
    }
    await t.pumpAndSettle();
    await done(t);
  });

  testWidgets('통계: a period with sign-ins only has no connection time, and the chart says that', (
    t,
  ) async {
    // kim signed in twice and connected to nothing.
    final api = FakeUsage()
      ..summary = (days) {
        final none = List<int>.filled(days, 0);
        return summaryAnswer(days)
          ..['totals'] = (rankRow(minutes: none, logins: 2)..remove('account'))
          ..['users'] = [rankRow(account: 'kim', minutes: none, logins: 2)]
          ..['desktops'] = <Map<String, dynamic>>[];
      };
    await open(t, api: api, size: const Size(760, 560), scale: 1.7);
    await tab(t, 'stats');
    final charts = t.widgetList<UsageBars>(find.byType(UsageBars)).toList();
    expect(charts, isNotEmpty);
    for (final chart in charts) {
      expect(chart.empty, '이 기간에는 연결 시간이 없어요.');
      expect(chart.values.every((value) => value == 0), isTrue);
    }
    // The row of who only signed in stands under it: "no records" would be
    // wrong there.
    await reach(t, rank('kim'), 'stats');
    expect(find.text('이 기간에는 기록이 없어요.'), findsNothing);
    await t.ensureVisible(find.byType(UsageBars).first);
    await t.pumpAndSettle();
    await monitoringPicture(t, boundary, 'win-stats-no-time-ko');
    await done(t);
  });

  testWidgets('nobody signed in is said in one line', (t) async {
    await open(
      t,
      api: FakeUsage(days: {usageToday: []})
        ..live = () => liveAnswer(logins: [], connections: []),
    );
    expect(text(t, find.byKey(const Key('monitoring-empty'))), '지금 로그인한 사람이 없어요.');
    expect(text(t, value('people')), '0명');
    expect(text(t, find.byKey(const Key('monitoring-pulse-peak'))), '아직 없음');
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

  testWidgets('내역 as a timeline: a line per person over the day', (t) async {
    var now = usageNow();
    final api = await open(
      t,
      clock: () => now,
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
    final view = find.byKey(const Key('monitoring-history-view'));
    expect(view, findsOneWidget);
    // The list is what opens; the timeline is asked for when it is chosen.
    expect(find.byKey(const Key('monitoring-history')), findsOneWidget);
    expect(api.count('timeline'), 1, reason: 'only today\'s line under 지금');
    await t.tap(find.descendant(of: view, matching: find.text('타임라인')));
    await t.pumpAndSettle();
    expect(asked(api), 'timeline $usageToday');
    expect(find.byKey(const Key('monitoring-history')), findsNothing);
    expect(text(t, find.byKey(const Key('monitoring-timeline-count'))), '3명 · 모두 5시간 28분');
    final tops = [for (final name in ['kim', 'admin', 'lee']) t.getTopLeft(lane(name)).dy];
    expect(tops, orderedEquals([...tops]..sort()));
    expect(textIn(lane('kim'), '5시간 27분'), findsOneWidget);
    // Kinds and the list of people belong to the list.
    expect(find.byKey(const Key('monitoring-kinds')), findsNothing);
    expect(who('kim'), findsNothing);
    // A bar says what it is under the pointer, and in a line when pressed.
    const words = 'kim · 디자인 VM · 11:05 ~ 11:47 · 42분 · 사용자가 끊음';
    final bar = find.byTooltip(words);
    expect(bar, findsOneWidget);
    expect(find.byTooltip('kim · TESTER · 08:45 ~ 지금 · 4시간 45분 · 진행 중'), findsOneWidget);
    expect(
      find.byTooltip('lee · 로그인 · 07:55 ~ 08:25 · 30분 · 자동 로그아웃 · 추정'),
      findsOneWidget,
    );
    expect(find.byKey(const Key('monitoring-timeline-detail')), findsNothing);
    await t.tap(bar);
    await t.pumpAndSettle();
    expect(text(t, find.byKey(const Key('monitoring-timeline-detail'))), words);
    await monitoringPicture(t, boundary, 'win-timeline-ko');
    // It stays chosen when the day is read again, and goes with a second press.
    final reads = api.count('timeline');
    now = now.add(const Duration(seconds: 31));
    await t.pump(const Duration(seconds: 31));
    await t.pumpAndSettle();
    expect(api.count('timeline'), greaterThan(reads));
    expect(text(t, find.byKey(const Key('monitoring-timeline-detail'))), words);
    await t.tap(bar);
    await t.pumpAndSettle();
    expect(find.byKey(const Key('monitoring-timeline-detail')), findsNothing);
    // A search leaves the lines it fits.
    await t.enterText(find.byKey(const Key('monitoring-search')), '개발');
    await t.pumpAndSettle();
    expect(lane('admin'), findsOneWidget);
    expect(lane('kim'), findsNothing);
    await t.enterText(find.byKey(const Key('monitoring-search')), '없는사람');
    await t.pumpAndSettle();
    expect(text(t, find.byKey(const Key('monitoring-timeline-empty'))), '조건에 맞는 기록이 없어요.');
    await t.tap(find.byKey(const Key('monitoring-search-clear')));
    await t.pumpAndSettle();

    // Another day: what ran on it, whenever it ended.
    await t.tap(find.byKey(const Key('monitoring-previous-day')));
    await t.pumpAndSettle();
    expect(api.calls, contains('timeline 2026-12-28'));
    expect(text(t, find.byKey(const Key('monitoring-timeline-count'))), '1명 · 모두 1시간 50분');
    expect(
      find.byTooltip('kim · TESTER · 22:10 ~ 12월 29일 01:20 · 3시간 10분 · 데스크톱 연결 끊김'),
      findsOneWidget,
    );
    await t.tap(find.byKey(const Key('monitoring-previous-day')));
    await t.pumpAndSettle();
    expect(text(t, find.byKey(const Key('monitoring-timeline-empty'))), '이날 연결이나 로그인이 없어요.');
    // Back to the list, on the same day.
    await t.tap(find.descendant(of: view, matching: find.text('목록')));
    await t.pumpAndSettle();
    expect(find.text('12월 27일 (일)'), findsOneWidget);
    expect(text(t, find.byKey(const Key('monitoring-empty'))), '이날 시작한 로그인이나 연결이 없어요.');
    final after = api.count('timeline');
    now = now.add(const Duration(minutes: 2));
    await t.pump(const Duration(minutes: 2));
    expect(api.count('timeline'), after, reason: 'the list asks for no timeline');
    await done(t);
  });

  testWidgets('내역 as a timeline: too many records, and a server that is away', (t) async {
    final api = FakeUsage();
    api.timeline = (day) => timelineAnswer(day, truncated: true);
    await open(t, api: api);
    await tab(t, 'history');
    api.timelineFailure = const BrokerException('network_error');
    await t.tap(
      find.descendant(
        of: find.byKey(const Key('monitoring-history-view')),
        matching: find.text('타임라인'),
      ),
    );
    await t.pumpAndSettle();
    expect(text(t, find.byKey(const Key('monitoring-empty'))), '서버에 연결하지 못했어요.');
    api.timelineFailure = null;
    await t.tap(find.byKey(const Key('monitoring-retry')));
    await t.pumpAndSettle();
    expect(lane('kim'), findsOneWidget);
    expect(find.text('기록이 너무 많아 일부만 그렸어요.'), findsOneWidget);
    await done(t);
  });

  testWidgets('통계: the period in numbers and pictures, then each person and desktop', (
    t,
  ) async {
    final api = await open(t);
    await tab(t, 'stats');
    // The period, and once the period of the same length before it.
    expect(api.calls.where((call) => call.startsWith('summary')), [
      'summary 2026-12-16 2026-12-22',
      'summary 2026-12-23 $usageToday',
    ]);
    expect(text(t, find.byKey(const Key('monitoring-period'))), '12월 23일 (수) ~ 12월 29일 (화)');
    // Four numbers, each against the seven days before.
    expect(text(t, stat('time')), '49시간 33분');
    expect(text(t, statNote('time')), '이전 7일보다 +42%');
    expect(text(t, stat('connections')), '21회');
    expect(text(t, statNote('connections')), '이전 7일보다 +200%');
    expect(text(t, stat('people')), '3명');
    expect(text(t, statNote('people')), '이전 7일보다 +200%');
    expect(text(t, stat('peak')), '3개');
    expect(text(t, statNote('peak')), '12월 29일 11:20');
    expect(find.byKey(const Key('monitoring-stat-average')), findsNothing);
    // Day by day, and by hour of the week.
    expect(textIn(find.byKey(const Key('monitoring-trend')), '날짜별 연결 시간'), findsOneWidget);
    expect(textIn(find.byKey(const Key('monitoring-heat')), '요일·시간별 연결 시간'), findsOneWidget);
    expect(text(t, find.byKey(const Key('monitoring-busiest'))), '월요일 9시에 가장 많아요');
    expect(
      t.getTopLeft(find.byKey(const Key('monitoring-trend'))).dy,
      t.getTopLeft(find.byKey(const Key('monitoring-heat'))).dy,
      reason: 'side by side in a wide window',
    );
    await monitoringPicture(t, boundary, 'win-stats-ko');
    await reach(t, rank('lee'), 'stats');
    expect(
      text(t, find.byKey(const Key('monitoring-stats-total'))),
      '모두 49시간 33분 · 연결 21회 · 로그인 28회',
    );
    expect(text(t, rankTime('kim')), '43시간 27분');
    expect(text(t, rankTime('admin')), '4시간 46분');
    expect(text(t, rankTime('lee')), '1시간 20분');
    expect(textIn(rank('kim'), '연결 7회 · 로그인 7회'), findsOneWidget);
    expect(textIn(rank('kim'), '88%'), findsOneWidget);
    // The longest first.
    expect(t.getTopLeft(rank('kim')).dy, lessThan(t.getTopLeft(rank('admin')).dy));
    expect(t.getTopLeft(rank('admin')).dy, lessThan(t.getTopLeft(rank('lee')).dy));
    // A row opens to its days, its last twelve weeks and its desktops.
    expect(detail('lee'), findsNothing);
    await t.tap(rank('lee'));
    await t.pumpAndSettle();
    expect(api.calls.last, 'summary 2026-10-12 $usageToday');
    expect(textIn(detail('lee'), '2일 / 7일'), findsOneWidget);
    expect(textIn(detail('lee'), '하루 평균'), findsOneWidget);
    expect(textIn(detail('lee'), '40분'), findsOneWidget);
    expect(textIn(detail('lee'), '날짜별 연결 시간'), findsOneWidget);
    expect(find.byKey(const ValueKey('monitoring-days-lee')), findsOneWidget);
    expect(textIn(detail('lee'), '최근 12주'), findsOneWidget);
    expect(find.byKey(const ValueKey('monitoring-calendar-lee')), findsOneWidget);
    expect(textIn(detail('lee'), '쓴 데스크톱'), findsOneWidget);
    expect(textIn(detail('lee'), 'TESTER'), findsOneWidget);
    expect(textIn(detail('lee'), '1시간 20분'), findsOneWidget);
    // Its days stand out in the chart above, and both colours are named.
    await reach(t, find.byKey(const Key('monitoring-trend')), 'stats');
    expect(textIn(find.byKey(const Key('monitoring-trend')), '전체'), findsOneWidget);
    expect(textIn(find.byKey(const Key('monitoring-trend')), 'lee'), findsOneWidget);
    await reach(t, detail('lee'), 'stats');
    await monitoringPicture(t, boundary, 'win-stats-open-ko');
    await reach(t, rank('lee'), 'stats');
    await t.tap(rank('lee'));
    await t.pumpAndSettle();
    expect(detail('lee'), findsNothing);
    // Another row: the twelve weeks are not asked for again.
    final reads = api.count('summary');
    await reach(t, rank('kim'), 'stats');
    await t.tap(rank('kim'));
    await t.pumpAndSettle();
    expect(find.byKey(const ValueKey('monitoring-calendar-kim')), findsOneWidget);
    expect(api.count('summary'), reads);

    await t.tap(find.text('데스크톱별'));
    await t.pumpAndSettle();
    await reach(t, rank('pve-150'), 'stats');
    expect(text(t, find.byKey(const Key('monitoring-stats-total'))), '모두 49시간 33분 · 연결 11회');
    expect(text(t, rankTime('pve-149')), '44시간 47분');
    expect(textIn(rank('pve-149'), 'TESTER'), findsOneWidget);
    expect(textIn(rank('pve-149'), '연결 7회 · 2명'), findsOneWidget);
    expect(textIn(rank('pve-150'), '개발 VM'), findsOneWidget);
    await t.tap(rank('pve-149'));
    await t.pumpAndSettle();
    await reach(t, textIn(detail('pve-149'), '누가 썼나'), 'stats');
    expect(textIn(detail('pve-149'), 'kim'), findsOneWidget);
    expect(textIn(detail('pve-149'), '43시간 27분'), findsOneWidget);
    expect(textIn(detail('pve-149'), '1시간 20분'), findsOneWidget);
    expect(textIn(detail('pve-149'), '쓴 데스크톱'), findsNothing);
    expect(find.byKey(const ValueKey('monitoring-calendar-pve-149')), findsOneWidget);
    await monitoringPicture(t, boundary, 'win-stats-desktop-ko');

    await t.tap(find.text('30일'));
    await t.pumpAndSettle();
    expect(asked(api), 'summary 2026-11-30 $usageToday');
    expect(api.calls, contains('summary 2026-10-31 2026-11-29'));
    expect(text(t, find.byKey(const Key('monitoring-period'))), '11월 30일 (월) ~ 12월 29일 (화)');
    expect(text(t, statNote('time')), startsWith('이전 30일보다 '));
    // One day: its hours instead of its days, and yesterday beside it.
    await t.tap(find.descendant(of: find.byKey(const Key('monitoring-range')), matching: find.text('오늘')));
    await t.pumpAndSettle();
    expect(asked(api), 'summary $usageToday $usageToday');
    expect(text(t, find.byKey(const Key('monitoring-period'))), '12월 29일 (화)');
    expect(text(t, statNote('time')), '어제 5시간');
    expect(text(t, statNote('connections')), '어제 1회');
    expect(text(t, statNote('peak')), '11:20');
    expect(textIn(find.byKey(const Key('monitoring-trend')), '시간별 연결 시간'), findsOneWidget);
    expect(find.byKey(const Key('monitoring-heat')), findsNothing);
    await monitoringPicture(t, boundary, 'win-stats-today-ko');
    await reach(t, rank('pve-149'), 'stats');
    await t.tap(rank('pve-149'));
    await t.pumpAndSettle();
    expect(textIn(detail('pve-149'), '날짜별 연결 시간'), findsNothing);
    await reach(t, textIn(detail('pve-149'), '누가 썼나'), 'stats');
    await done(t);
  });

  testWidgets('통계: the period before with nothing in it, or not known', (t) async {
    final api = FakeUsage()
      ..earlier = (days) => summaryAnswer(days)
        ..['totals'] = (rankRow(minutes: List.filled(days, 0))..remove('account'))
        ..['users'] = <Object>[];
    await open(t, api: api);
    await tab(t, 'stats');
    expect(text(t, statNote('time')), '이전 7일엔 없었어요');
    expect(text(t, statNote('people')), '이전 7일엔 없었어요');
    // The days before could not be read: the numbers stand without a word
    // about them, and nothing says the server is away.
    api.earlier = (days) => throw const BrokerException('server_restarting', 503);
    await t.tap(find.text('30일'));
    await t.pumpAndSettle();
    expect(text(t, stat('time')), isNot('—'));
    expect(text(t, statNote('time')).trim(), isEmpty);
    expect(failureLine, findsNothing);
    await done(t);
  });

  testWidgets('a server before 1.2.124: the three tabs as they were, nothing asked that it lacks', (
    t,
  ) async {
    final previews = FakePreviews()..offeredIds.addAll(['pve-149', 'pve-150']);
    final api = await open(
      t,
      api: FakeUsage()..level = 1,
      previews: previews,
      machines: () => [machine('pve-149'), machine('pve-150')],
    );
    // 지금: the cards, without today's line and without a rate.
    expect(find.byKey(const Key('monitoring-pulse')), findsNothing);
    expect(textIn(connection('pve-149'), 'TESTER'), findsOneWidget);
    expect(figures('pve-149'), findsNothing);
    expect(text(t, running('pve-149')), '4:45:07');
    // Pictures come from the list of desktops, which that server has.
    expect(previews.reads.toSet(), {'pve-149', 'pve-150'});
    // 내역: the list alone.
    await tab(t, 'history');
    expect(find.byKey(const Key('monitoring-history-view')), findsNothing);
    expect(text(t, find.byKey(const Key('monitoring-history-count'))), '7건 · 로그인 4회 · 연결 3회');
    // 통계: the daily average where the most at once is not known, the days
    // as columns, no hours of the week.
    await tab(t, 'stats');
    expect(text(t, stat('time')), '49시간 33분');
    expect(text(t, statNote('time')), '이전 7일보다 +42%');
    expect(find.byKey(const Key('monitoring-stat-peak')), findsNothing);
    expect(text(t, stat('average')), '7시간 4분');
    expect(find.byKey(const Key('monitoring-trend')), findsOneWidget);
    expect(find.byKey(const Key('monitoring-heat')), findsNothing);
    await reach(t, rank('kim'), 'stats');
    await t.tap(rank('kim'));
    await t.pumpAndSettle();
    expect(find.byKey(const ValueKey('monitoring-calendar-kim')), findsOneWidget);
    await t.tap(find.descendant(of: find.byKey(const Key('monitoring-range')), matching: find.text('오늘')));
    await t.pumpAndSettle();
    expect(find.byKey(const Key('monitoring-trend')), findsNothing);
    await t.pump(const Duration(minutes: 2));
    expect(api.count('timeline'), 0);
    await monitoringPicture(t, boundary, 'win-stats-older-server-ko');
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

    testWidgets('its date picker goes with it', (t) async {
      var signedIn = true;
      await open(t, current: () => signedIn);
      await tab(t, 'history');
      await t.tap(find.byKey(const Key('monitoring-day')));
      await t.pumpAndSettle();
      expect(find.byType(DatePickerDialog), findsOneWidget);
      signedIn = false;
      await t.pump(const Duration(seconds: 1));
      await t.pumpAndSettle();
      expect(find.byType(DatePickerDialog), findsNothing);
      expect(window, findsNothing);
      expect(find.text('kim'), findsNothing);
      expect(find.byKey(const Key('open')).hitTestable(), findsOneWidget);
      await done(t);
    });

    testWidgets('its menu of people goes with it', (t) async {
      // A narrow window has the people as a menu.
      final api = await open(t, size: const Size(400, 800));
      await tab(t, 'history');
      await t.tap(find.byKey(const Key('monitoring-who-menu')));
      await t.pumpAndSettle();
      expect(find.byType(PopupMenuItem<String>), findsWidgets);
      api.failure = const BrokerException('session_expired', 401);
      await t.pump(const Duration(seconds: 5));
      await t.pumpAndSettle();
      expect(find.byType(PopupMenuItem<String>), findsNothing);
      expect(window, findsNothing);
      expect(find.byKey(const Key('open')).hitTestable(), findsOneWidget);
      await done(t);
    });

    testWidgets('what the app says above the window stays, the window goes', (t) async {
      var signedIn = true;
      await open(t, current: () => signedIn);
      // The app's own word about the sign-in comes first, above everything.
      unawaited(
        showDialog<void>(
          context: t.element(find.byKey(const Key('open'))),
          builder: (_) => const AlertDialog(title: Text('the sign-in ended')),
        ),
      );
      await t.pumpAndSettle();
      expect(window, findsOneWidget);
      signedIn = false;
      await t.pump(const Duration(seconds: 1));
      await t.pumpAndSettle();
      expect(window, findsNothing);
      expect(find.text('the sign-in ended'), findsOneWidget);
      // The same with a date picker of the window between the two.
      await t.tapAt(const Offset(4, 4));
      await t.pumpAndSettle();
      expect(find.text('the sign-in ended'), findsNothing);
      signedIn = true;
      await t.tap(find.byKey(const Key('open')));
      await t.pumpAndSettle();
      await tab(t, 'history');
      await t.tap(find.byKey(const Key('monitoring-day')));
      await t.pumpAndSettle();
      unawaited(
        showDialog<void>(
          context: t.element(find.byKey(const Key('open'))),
          builder: (_) => const AlertDialog(title: Text('the sign-in ended')),
        ),
      );
      await t.pumpAndSettle();
      expect(find.byType(DatePickerDialog), findsOneWidget);
      signedIn = false;
      await t.pump(const Duration(seconds: 1));
      await t.pumpAndSettle();
      expect(find.byType(DatePickerDialog), findsNothing);
      expect(window, findsNothing);
      expect(find.text('the sign-in ended'), findsOneWidget);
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
    for (final (name, size, scale, mode, large) in const [
      ('wide', Size(1440, 900), 1.0, ThemeMode.light, false),
      ('wide-dark', Size(1440, 900), 1.0, ThemeMode.dark, false),
      ('small', Size(760, 560), 1.0, ThemeMode.light, false),
      ('narrow', Size(600, 720), 1.0, ThemeMode.dark, false),
      ('large-text', Size(1280, 800), 2.0, ThemeMode.light, false),
      ('small-large-text', Size(760, 560), 1.6, ThemeMode.light, false),
      // 크게 보기: a board, a board on a large screen, and windows with no
      // room for one.
      ('board', Size(1600, 900), 1.0, ThemeMode.light, true),
      ('board-dark', Size(1920, 1080), 1.0, ThemeMode.dark, true),
      ('board-large-text', Size(1920, 1080), 1.5, ThemeMode.light, true),
      ('large-1000', Size(1000, 700), 1.0, ThemeMode.light, true),
      ('large-short', Size(1400, 600), 1.3, ThemeMode.dark, true),
    ]) {
      testWidgets('every tab fits the window: $name, ${language.name}', (
        t,
      ) async {
        await AppLanguageController.instance.select(language);
        final previews = FakePreviews()
          ..offeredIds.addAll(['pve-149', 'pve-150'])
          ..answers['pve-149'] = captured()
          ..answers['pve-150'] = captured();
        await open(
          t,
          size: size,
          scale: scale,
          mode: mode,
          large: large,
          previews: previews,
          machines: () => [machine('pve-149'), machine('pve-150')],
        );
        final screen = Offset.zero & size;
        // 크게 보기 is a board where the window is wide, and where it is not
        // (or too short for lists of their own) the tab as it is.
        expect(
          find.byKey(const Key('monitoring-board')),
          name.startsWith('board') ? findsOneWidget : findsNothing,
          reason: name,
        );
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
        final timeline = find.descendant(
          of: find.byKey(const Key('monitoring-history-view')),
          matching: find.text(language == AppLanguage.ko ? '타임라인' : 'Timeline'),
        );
        await t.ensureVisible(timeline);
        await t.pumpAndSettle();
        await t.tap(timeline);
        await t.pumpAndSettle();
        expect(lane('kim'), findsOneWidget);
        await look('timeline');
        await tab(t, 'stats');
        await look('stats');
        // Where the whole window scrolls the row may be further down.
        await reach(t, rank('kim'), 'stats');
        await t.tap(rank('kim'));
        await t.pumpAndSettle();
        expect(detail('kim'), findsOneWidget);
        await reach(t, find.byKey(const ValueKey('monitoring-calendar-kim')), 'stats');
        await look('stats-open');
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
      // Who is here now, then today's line by the server's own day.
      expect(api.usage.calls, ['live', 'timeline $usageToday']);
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
