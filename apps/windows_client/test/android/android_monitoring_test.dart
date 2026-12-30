// 모니터링 in the Android app: the administrator's button on the first screen
// and the window on a phone, a phone on its side and a tablet.
// In-process fixtures only: no server, VM or device.
import 'package:flutter/material.dart';
import 'package:flutter/rendering.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_app.dart';
import 'package:multitap_client/android/android_application.dart';
import 'package:multitap_client/android/android_store.dart';
import 'package:multitap_client/l10n/l10n.dart';

import '../helpers/both_devices.dart' show BothWatch, loadProductFonts;
import '../helpers/pump_work.dart';
import '../helpers/usage_fixture.dart';
import '../i18n/hangul_audit.dart';
import '../monitoring_window_test.dart'
    show
        connection,
        detail,
        lane,
        monitoringPicture,
        person,
        rank,
        reach,
        running,
        stat,
        textIn,
        value,
        window;
import 'android_launcher_test.dart' show MemoryStore, mainButton;

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  setUpAll(loadProductFonts);
  tearDown(() async {
    await AppLanguageController.instance.select(AppLanguage.auto);
    for (final channel in [AndroidStore.channel, AndroidApplication.channel]) {
      TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
          .setMockMethodCallHandler(channel, null);
    }
  });

  final boundary = GlobalKey();
  final watches = <BothWatch>[];
  final button = find.byKey(const Key('open-monitoring'));
  final menuEntry = find.byKey(const ValueKey('open-monitoring-menu'));

  /// Signed in as "admin" on a phone of this size.
  Future<UsageBroker> launcher(
    WidgetTester t,
    UsageBroker api, {
    Size size = const Size(360, 800),
    double text = 1,
    bool television = false,
    AppLanguage language = AppLanguage.ko,
  }) async {
    watches.clear();
    if (television) {
      TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
          .setMockMethodCallHandler(
            AndroidApplication.channel,
            (call) async => call.method == 'isTelevision' ? true : null,
          );
    }
    t.view.physicalSize = const Size(360, 800);
    t.view.devicePixelRatio = 1;
    addTearDown(t.view.reset);
    addTearDown(t.platformDispatcher.clearTextScaleFactorTestValue);
    MemoryStore(origin: 'https://vdi.example', username: 'admin')
      ..prefs['launcher.view'] = 'cards'
      ..prefs['appearance.language'] = language.name
      ..install();
    await t.pumpWidget(
      RepaintBoundary(
        key: boundary,
        child: AndroidVdiApp(
          television: television ? true : null,
          hardwareKeyboard: television ? true : null,
          apiFactory: (_) => api,
          desktopWatchFactory: (_, _) {
            watches.add(BothWatch());
            return watches.last;
          },
        ),
      ),
    );
    await t.pumpAndSettle();
    await t.enterText(
      find.byKey(const Key('sign-in-password')),
      'synthetic-password',
    );
    await t.ensureVisible(find.byKey(const Key('login-submit')));
    await t.tap(find.byKey(const Key('login-submit')));
    await pumpWork(t);
    await t.pumpAndSettle();
    t.view.physicalSize = size;
    t.platformDispatcher.textScaleFactorTestValue = text;
    await t.pumpAndSettle();
    return api;
  }

  Future<void> tab(WidgetTester t, String name) async {
    await t.ensureVisible(find.byKey(Key('monitoring-tab-$name')));
    await t.pumpAndSettle();
    await t.tap(find.byKey(Key('monitoring-tab-$name')));
    await t.pumpAndSettle();
  }

  Future<void> done(WidgetTester t) async {
    expect(t.takeException(), isNull);
    await t.pumpWidget(const SizedBox.shrink());
    await t.pump(const Duration(seconds: 1));
  }

  void inside(WidgetTester t, Finder part, Size size) {
    final rect = t.getRect(part), screen = Offset.zero & size;
    expect(screen.contains(rect.topLeft), isTrue, reason: '$part $rect');
    expect(screen.contains(rect.bottomRight), isTrue, reason: '$part $rect');
  }

  testWidgets('an administrator has the button in the header, and it opens the window', (
    t,
  ) async {
    final api = await launcher(t, UsageBroker());
    expect(button, findsOneWidget);
    expect(t.widget<IconButton>(button).tooltip, '모니터링');
    // A finger's target, on the screen with the header's other buttons.
    expect(t.getSize(button).shortestSide, greaterThanOrEqualTo(48));
    for (final part in [
      button,
      find.byKey(const Key('android-update-check')),
      find.byKey(const Key('open-app-settings')),
      find.byKey(const Key('account-menu')),
    ]) {
      inside(t, part, const Size(360, 800));
    }
    // The desktops are where they were.
    expect(mainButton('pve-149'), findsOneWidget);
    expect(api.usage.calls, isEmpty);
    await monitoringPicture(t, boundary, 'android-launcher-admin');
    await t.tap(button);
    await t.pumpAndSettle();
    expect(window, findsOneWidget);
    // The whole screen is the window.
    expect(t.getSize(window), const Size(360, 800));
    // Who is here now, then today's line by the server's own day.
    expect(api.usage.calls, ['live', 'timeline $usageToday']);
    // The desktops in use one under another, each a card of the screen's width.
    expect(textIn(connection('pve-149'), 'TESTER'), findsOneWidget);
    expect(t.widget<Text>(running('pve-149')).data, isNot('—'));
    await monitoringPicture(t, boundary, 'android-now-ko');
    await reach(t, connection('pve-150'), 'now');
    expect(
      t.getTopLeft(connection('pve-149')).dy,
      lessThan(t.getTopLeft(connection('pve-150')).dy),
    );
    expect(t.getSize(connection('pve-149')).width, greaterThan(300));
    // Then who is signed in.
    await reach(t, person('admin'), 'now');
    expect(person('kim'), findsOneWidget);
    expect(
      find.descendant(of: person('admin'), matching: find.byKey(const Key('monitoring-me'))),
      findsOneWidget,
    );
    await monitoringPicture(t, boundary, 'android-now-people-ko');
    await reach(t, find.byKey(const Key('monitoring-close')), 'now');
    // Buttons by finger.
    for (final key in ['monitoring-refresh', 'monitoring-close']) {
      expect(t.getSize(find.byKey(Key(key))).shortestSide, greaterThanOrEqualTo(48));
    }
    await t.tap(find.byKey(const Key('monitoring-close')));
    await t.pumpAndSettle();
    expect(window, findsNothing);
    expect(button, findsOneWidget);
    await done(t);
  });

  testWidgets('the back key closes the window, not the app', (t) async {
    await launcher(t, UsageBroker());
    await t.tap(button);
    await t.pumpAndSettle();
    expect(window, findsOneWidget);
    await t.binding.handlePopRoute();
    await t.pumpAndSettle();
    expect(window, findsNothing);
    expect(mainButton('pve-149'), findsOneWidget);
    await done(t);
  });

  testWidgets('a person has no such button', (t) async {
    final api = await launcher(t, UsageBroker(role: 'user'));
    expect(mainButton('pve-149'), findsOneWidget);
    expect(button, findsNothing);
    await t.tap(find.byKey(const Key('account-menu')));
    await t.pumpAndSettle();
    expect(menuEntry, findsNothing);
    expect(api.usage.calls, isEmpty);
    await done(t);
  });

  testWidgets('an administrator of a server without it has no such button', (
    t,
  ) async {
    final api = await launcher(t, UsageBroker(usage: FakeUsage()..offered = false));
    expect(mainButton('pve-149'), findsOneWidget);
    expect(button, findsNothing);
    expect(api.usage.calls, isEmpty);
    await done(t);
  });

  testWidgets('a phone on its side has it in the account menu, by name', (
    t,
  ) async {
    final api = await launcher(t, UsageBroker(), size: const Size(800, 360));
    expect(button, findsNothing);
    await t.tap(find.byKey(const Key('account-menu')));
    await t.pumpAndSettle();
    expect(menuEntry, findsOneWidget);
    expect(find.descendant(of: menuEntry, matching: find.text('모니터링')), findsOneWidget);
    await monitoringPicture(t, boundary, 'android-landscape-menu');
    await t.tap(menuEntry);
    await t.pumpAndSettle();
    expect(window, findsOneWidget);
    expect(api.usage.calls, ['live', 'timeline $usageToday']);
    await monitoringPicture(t, boundary, 'android-landscape-now');
    // Everything is reachable though the screen is short.
    await tab(t, 'history');
    await t.ensureVisible(find.text('07:55 ~ 08:25'));
    await t.pumpAndSettle();
    expect(t.takeException(), isNull);
    await done(t);
  });

  testWidgets('내역 on a phone: whose and which kind are two menus in one row', (
    t,
  ) async {
    final api = await launcher(t, UsageBroker());
    await t.tap(button);
    await t.pumpAndSettle();
    await tab(t, 'history');
    final count = find.byKey(const Key('monitoring-history-count'));
    final whoMenu = find.byKey(const Key('monitoring-who-menu'));
    final kindMenu = find.byKey(const Key('monitoring-kind-menu'));
    expect(t.widget<Text>(count).data, '7건 · 로그인 4회 · 연결 3회');
    expect(find.descendant(of: whoMenu, matching: find.text('전체 7건')), findsOneWidget);
    expect(find.descendant(of: kindMenu, matching: find.text('전체')), findsOneWidget);
    expect((t.getRect(whoMenu).center.dy - t.getRect(kindMenu).center.dy).abs(), lessThan(2));
    for (final menu in [whoMenu, kindMenu]) {
      inside(t, menu, const Size(360, 800));
      expect(t.getSize(menu).height, greaterThanOrEqualTo(48));
    }
    // A sign-in says what it is where the kind has no place beside the name.
    expect(find.text('로그인 · Android 1.1.73 · 10.0.0.31'), findsWidgets);
    await monitoringPicture(t, boundary, 'android-history-ko');
    await t.tap(kindMenu);
    await t.pumpAndSettle();
    await t.tap(find.text('연결').last);
    await t.pumpAndSettle();
    expect(t.widget<Text>(count).data, '3건');
    expect(find.descendant(of: kindMenu, matching: find.text('연결')), findsOneWidget);
    await t.tap(whoMenu);
    await t.pumpAndSettle();
    await t.tap(find.text('kim 3건'));
    await t.pumpAndSettle();
    expect(api.usage.calls.lastWhere((call) => call != 'live'), 'events $usageToday $usageToday kim 1');
    expect(find.descendant(of: whoMenu, matching: find.text('kim 3건')), findsOneWidget);
    expect(t.widget<Text>(count).data, '2건');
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
    expect(window, findsNothing);
    expect(person('kim'), findsNothing);
    final reads = api.usage.calls.length;
    await t.pump(const Duration(seconds: 30));
    expect(api.usage.calls.length, reads);
    await done(t);
  });

  for (final language in [AppLanguage.ko, AppLanguage.en]) {
    for (final (name, size, text) in const [
      ('phone', Size(360, 800), 1.0),
      ('phone-small', Size(360, 640), 1.0),
      ('phone-large', Size(360, 800), 2.0),
      ('landscape', Size(800, 360), 1.0),
      ('landscape-large', Size(800, 360), 2.0),
      ('fold', Size(690, 780), 1.0),
      ('tablet', Size(1280, 800), 1.0),
    ]) {
      testWidgets('every tab fits the screen: $name, ${language.name}', (
        t,
      ) async {
        final api = await launcher(
          t,
          UsageBroker(),
          size: size,
          text: text,
          language: language,
        );
        if (button.evaluate().isEmpty) {
          await t.tap(find.byKey(const Key('account-menu')));
          await t.pumpAndSettle();
          await t.tap(menuEntry);
        } else {
          await t.tap(button);
        }
        await t.pumpAndSettle();
        expect(window, findsOneWidget);
        expect(api.usage.count('live'), greaterThan(0));
        Future<void> look(String what) async {
          expect(t.takeException(), isNull, reason: what);
          await monitoringPicture(t, boundary, 'android-fit-$name-${language.name}-$what');
          if (language == AppLanguage.en) {
            expectNoHangul(t, '$name $what', allow: const {'개발 VM', '디자인 VM'});
          }
          if (text > 1 || what != 'now') return;
          // The four names above their numbers are whole, on one line.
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

        inside(t, find.byKey(const Key('monitoring-title')), size);
        inside(t, find.byKey(const Key('monitoring-close')), size);
        inside(t, value('people'), size);
        await look('now');
        // A window that is the whole screen already has nothing to enlarge;
        // one inside the screen (a tablet, an open fold) has 크게 보기.
        final whole = size.width / text < 640 || size.height / text < 520;
        final large = find.byKey(const Key('monitoring-large'));
        expect(large, whole ? findsNothing : findsOneWidget, reason: name);
        if (!whole) {
          inside(t, large, size);
          final close = find.byKey(const Key('monitoring-close'));
          final before = t.getRect(close).right;
          await t.tap(large);
          await t.pumpAndSettle();
          // The whole screen, and on a tablet the three parts side by side.
          expect(t.getRect(close).right, greaterThan(before + 20), reason: name);
          expect(t.getRect(close).right, greaterThan(size.width - 40));
          expect(
            find.byKey(const Key('monitoring-board')),
            name == 'tablet' ? findsOneWidget : findsNothing,
            reason: name,
          );
          inside(t, find.byKey(const Key('monitoring-close')), size);
          await look('now-large');
          await t.tap(large);
          await t.pumpAndSettle();
          expect(t.getRect(close).right, before, reason: name);
        }
        if (text == 1 && size.width == 360) {
          // One line under the list on a phone.
          await reach(t, find.byKey(const Key('monitoring-now-note')), 'now');
          final note = t.renderObject<RenderBox>(
            find.byKey(const Key('monitoring-now-note')),
          );
          expect(note.size.height, lessThan(22), reason: 'two lines');
          // Since when is whole, on the line that says what it is (how long
          // follows the device's clock here, so only its place is looked at).
          final since = textIn(
            person('kim'),
            language == AppLanguage.ko ? '08:40부터' : 'Since 08:40',
          );
          final render = t.renderObject<RenderParagraph>(
            find.descendant(of: since, matching: find.byType(RichText)),
          );
          expect(render.didExceedMaxLines, isFalse);
          final name = t.getRect(
            textIn(person('kim'), language == AppLanguage.ko ? '로그인' : 'Sign-in'),
          );
          expect((t.getRect(since).center.dy - name.center.dy).abs(), lessThan(4));
          expect(t.getRect(since).left, greaterThan(name.right));
          // On a card every line is whole.
          await reach(t, connection('pve-149'), 'now');
          for (final words in [
            'TESTER',
            '2560×1440 · 60fps · 8.4Mbps',
            'Windows 1.1.109 · 192.168.0.17',
            language == AppLanguage.ko ? '08:45부터' : 'Since 08:45',
          ]) {
            final line = t.renderObject<RenderParagraph>(
              find.descendant(
                of: textIn(connection('pve-149'), words),
                matching: find.byType(RichText),
              ),
            );
            expect(line.didExceedMaxLines, isFalse, reason: words);
          }
        }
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
        expect(stat('time'), findsOneWidget);
        await look('stats');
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

  testWidgets('a television reaches the button and the window with the remote', (
    t,
  ) async {
    await launcher(t, UsageBroker(), size: const Size(960, 540), television: true);
    expect(button, findsOneWidget);
    // The remote's OK on the focused button opens it.
    Focus.of(t.element(find.descendant(of: button, matching: find.byType(Icon)))).requestFocus();
    await t.pumpAndSettle();
    await t.sendKeyEvent(LogicalKeyboardKey.select);
    await t.pumpAndSettle();
    expect(window, findsOneWidget);
    expect(connection('pve-149'), findsOneWidget);
    await t.sendKeyEvent(LogicalKeyboardKey.escape);
    await t.pumpAndSettle();
    expect(window, findsNothing);
    await done(t);
  });
}
