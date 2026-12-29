import 'dart:io';

import 'package:flutter/gestures.dart';
import 'package:flutter/material.dart';
import 'package:flutter/rendering.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/launcher_memory.dart';
import 'package:multitap_client/data/session_activity.dart';
import 'package:multitap_client/l10n/l10n.dart';
import 'package:multitap_client/ui/app_theme.dart';
import 'package:multitap_client/ui/app_info_dialog.dart';
import 'package:multitap_client/ui/components.dart';
import 'package:multitap_client/ui/desktop_organizer.dart';
import 'package:multitap_client/ui/korean_text.dart';
import 'package:multitap_client/ui/launcher_view_menu.dart';
import 'package:multitap_client/ui/sign_in_screen.dart';
import 'package:multitap_client/ui/workspace_header.dart';

import 'auth_flow_test.dart' show TestLoginMemory;

Future<void> _fonts(WidgetTester tester) => tester.runAsync(() async {
  final loader = FontLoader('Pretendard');
  for (final weight in ['Regular', 'Medium', 'SemiBold', 'Bold']) {
    loader.addFont(
      Future.value(
        ByteData.sublistView(
          await File('assets/fonts/Pretendard-$weight.otf').readAsBytes(),
        ),
      ),
    );
  }
  await loader.load();
});

Finder _key(String value) => find.byKey(Key(value));

Future<void> _mount(
  WidgetTester tester,
  Widget child, {
  required Size size,
  double scale = 1,
  Brightness brightness = Brightness.dark,
}) async {
  tester.view.devicePixelRatio = 1;
  tester.view.physicalSize = size;
  addTearDown(tester.view.reset);
  await tester.pumpWidget(
    MaterialApp(
      theme: buildAppTheme(brightness: brightness),
      builder: (_, child) => MediaQuery(
        data: MediaQueryData(size: size, textScaler: TextScaler.linear(scale)),
        child: child!,
      ),
      home: Scaffold(body: child),
    ),
  );
  await tester.pump();
}

void main() {
  // An administrator with everything the row can hold at once: Host updates,
  // 모니터링, the notice bell, a new app version and a long account name.
  // Nothing overflows or covers another at any width, and the names go one by
  // one as the row runs out of room: 모니터링 before the brand is any smaller,
  // then Host 업데이트, 새 버전 and the account's name before the brand is
  // under six tenths of its size.
  for (final language in [AppLanguage.ko, AppLanguage.en]) {
    for (final scale in [1.0, 1.15, 1.3, 2.0]) {
      testWidgets('an administrator\'s header holds every control $language $scale', (
        tester,
      ) async {
        await _fonts(tester);
        await AppLanguageController.instance.select(language);
        addTearDown(
          () => AppLanguageController.instance.select(AppLanguage.auto),
        );
        final now = DateTime.utc(2026, 12, 29);
        final activity = SessionActivity(clock: () => now);
        SessionAccess policy(bool enabled) => SessionAccess(
          serverTime: now,
          idleDeadline: enabled ? now.add(const Duration(minutes: 30)) : null,
          idleTimeout: const Duration(minutes: 30),
          warning: const Duration(minutes: 1),
          idleEnabled: enabled,
        );
        activity.start(
          policy(true),
          record: () async => policy(true),
          onTerminal: (_) {},
          setIdle: (value) async => policy(value),
        );
        // The launcher's own margins (workspace_shell.dart).
        double side(double width) => width < 600
            ? 16
            : width < 1100
            ? 32
            : 48;
        Future<void> show(double width) => _mount(
          tester,
          Column(
            children: [
              WorkspaceHeader(
                side: side(width),
                columnWidth: 4000,
                isDemo: false,
                accountLabel: '아주 긴 사용자 이름이 있는 테스트 계정',
                server: 'synthetic.example.com',
                version: '1.1.108',
                update: '1.1.109',
                hostUpdates: 12,
                onHostUpdates: () {},
                sessionAccess: activity,
                noticeBell: const SizedBox(
                  key: Key('bell'),
                  width: HeaderControl.height,
                  height: HeaderControl.height,
                ),
                onMonitoring: () {},
                onUpdates: () {},
                onClientInfo: () {},
                onLog: () {},
                onChangePassword: () {},
                onSignOut: () {},
              ),
            ],
          ),
          size: Size(width, 640),
          scale: scale,
        );
        // In the order their names go.
        const names = [
          'open-monitoring',
          'open-host-updates',
          'check-client-updates',
          'workspace-account',
        ];
        const shares = [1.0, .6, .6, .6];
        // By name: the control holds its words (the account's button its
        // arrow, which comes and goes with the name; its letter is words too).
        bool worded(String key) => find
            .descendant(
              of: _key(key),
              matching: key == 'workspace-account'
                  ? find.byIcon(Icons.expand_more_rounded)
                  : find.byType(KeepAllText),
            )
            .evaluate()
            .isNotEmpty;
        Rect brandSlot() => tester.getRect(
          find
              .ancestor(of: find.byType(Brand), matching: find.byType(Align))
              .first,
        );
        // How wide each control is by name, and the brand at its own size:
        // read where there is room for all of it.
        await show(4000);
        expect(tester.takeException(), isNull);
        final byName = [
          for (final key in names) tester.getRect(_key(key)).width,
        ];
        final brand = tester.getRect(find.byType(Brand)).width;
        expect(brandSlot().width, greaterThan(brand + 1000));
        for (final key in names) {
          expect(worded(key), isTrue, reason: key);
        }
        final seen = <double, List<bool>>{};
        for (final width in <double>[
          for (var w = 601.0; w <= 1320; w += 7) w,
          600,
          746,
          759,
          760,
          840,
          999,
          1000,
          1099,
          1100,
          1280,
          1600,
        ]) {
          await show(width);
          final at = '$width';
          expect(tester.takeException(), isNull, reason: at);
          final edge = side(width);
          final row = [
            brandSlot(),
            for (final key in [
              'open-host-updates',
              'open-monitoring',
              'bell',
              'check-client-updates',
              'open-app-settings',
              'workspace-account',
            ])
              tester.getRect(_key(key)),
          ];
          for (var i = 1; i < row.length; i++) {
            expect(
              row[i - 1].right,
              lessThanOrEqualTo(row[i].left - HeaderControl.gap + .1),
              reason: '$at control $i',
            );
            expect(row[i].height, HeaderControl.height, reason: '$at $i');
          }
          expect(row.first.left, closeTo(edge, .1), reason: at);
          expect(row.last.right, closeTo(width - edge, .1), reason: at);
          final widths = [
            for (final key in names) tester.getRect(_key(key)).width,
          ];
          final named = [for (final key in names) worded(key)];
          seen[width] = named;
          if (width / scale < HeaderControl.compactWidth) {
            expect(named, everyElement(isFalse), reason: at);
            continue;
          }
          // What the row had left for the brand with every name there, and
          // which names had to go for it.
          var room = row.first.width;
          for (var i = 0; i < names.length; i++) {
            if (!named[i]) room -= byName[i] - widths[i];
          }
          var going = true;
          for (var i = 0; i < names.length; i++) {
            going = going && room < brand * shares[i] - .01;
            expect(named[i], !going, reason: '$at ${names[i]} room $room');
            if (going) room += byName[i] - widths[i];
            if (named[i]) {
              expect(widths[i], closeTo(byName[i], .1), reason: at);
            }
          }
          // The brand is whole wherever 모니터링 is shown by name.
          final shown = tester.getRect(find.byType(Brand)).width;
          if (named.first) expect(shown, closeTo(brand, .5), reason: at);
          if (named[1]) {
            expect(shown, greaterThanOrEqualTo(brand * .6 - .5), reason: at);
          }
        }
        if (language == AppLanguage.ko && scale == 1.0) {
          // In the smallest window (760 px outside, 746 inside) Host 업데이트
          // is a mark as well, and the brand whole for it.
          expect(seen[746], [false, false, true, true]);
          expect(seen[760], [false, false, true, true]);
          expect(seen[840], [false, true, true, true]);
          expect(seen[1280], [true, true, true, true]);
        }
        expect(seen[1600], [true, true, true, true]);
        await tester.pumpWidget(const SizedBox.shrink());
        activity.dispose();
      });
    }
  }

  for (final size in [
    const Size(1280, 800),
    const Size(760, 640),
    const Size(360, 640),
  ]) {
    for (final scale in [1.0, 2.0]) {
      testWidgets(
        'header actions reach the right edge with real idle $size $scale',
        (tester) async {
          await _fonts(tester);
          var now = DateTime.utc(2026, 11, 6);
          final activity = SessionActivity(clock: () => now);
          // Ten seconds more at the start, gone by this clock below: the
          // real clock beside it then leaves the words alone on a busy machine.
          var more = const Duration(seconds: 10);
          SessionAccess policy(bool enabled) => SessionAccess(
            serverTime: now,
            idleDeadline: enabled
                ? now.add(const Duration(minutes: 30) + more)
                : null,
            idleTimeout: const Duration(minutes: 30) + more,
            warning: const Duration(minutes: 1),
            idleEnabled: enabled,
          );
          activity.start(
            policy(true),
            record: () async => policy(true),
            onTerminal: (_) {},
            setIdle: (value) async => policy(value),
          );
          now = now.add(more);
          more = Duration.zero;
          addTearDown(activity.dispose);
          var updates = 0;
          await _mount(
            tester,
            Column(
              children: [
                WorkspaceHeader(
                  side: 16,
                  columnWidth: 1400,
                  isDemo: false,
                  accountLabel: '아주 긴 사용자 이름이 있는 테스트 계정',
                  server: 'synthetic.example.com',
                  version: '1.0.19',
                  update: '1.0.19',
                  hostUpdates: 5,
                  sessionAccess: activity,
                  onUpdates: () => updates++,
                  onClientInfo: () {},
                  onLog: () {},
                  onChangePassword: () {},
                  onSignOut: () {},
                ),
              ],
            ),
            size: size,
            scale: scale,
          );
          expect(tester.takeException(), isNull);
          final account = tester.getRect(_key('workspace-account'));
          final update = tester.getRect(_key('check-client-updates'));
          final idle = tester.getRect(_key('session-idle-badge'));
          expect(
            account.right,
            closeTo(size.width - 16, .1),
            reason: 'No unused trailing flex allocation',
          );
          // Room for it between the buttons: from 1000 text-scaled pixels on;
          // else a line of its own below them, at the same edge.
          final wide = size.width / scale >= HeaderControl.idleSwitchWidth;
          final toggle = tester.getRect(_key('session-idle-switch'));
          expect(idle.right, lessThanOrEqualTo(toggle.left + .1));
          if (wide) {
            expect(toggle.right, lessThanOrEqualTo(account.left));
          } else {
            expect(idle.top, greaterThanOrEqualTo(account.bottom));
            expect(toggle.right, closeTo(size.width - 16, 2));
          }
          expect((account.center.dy - update.center.dy).abs(), lessThan(.1));
          expect(account.height, greaterThanOrEqualTo(36));
          expect(update.height, greaterThanOrEqualTo(36));
          // Always by name with its switch, at every width.
          const name = '자동 로그아웃 ';
          final paragraph = tester.renderObject<RenderParagraph>(
            find.descendant(
              of: find.text('${name}30:00'),
              matching: find.byType(RichText),
            ),
          );
          expect(paragraph.didExceedMaxLines, isFalse);
          final textBoxes = paragraph.getBoxesForSelection(
            TextSelection(
              baseOffset: 0,
              extentOffset: paragraph.text.toPlainText().length,
            ),
          );
          expect(textBoxes.map((box) => box.top).toSet(), hasLength(1));
          final beforeWidth = idle.width;
          now = now.add(const Duration(seconds: 1));
          await tester.pump(const Duration(seconds: 1));
          expect(
            tester.getRect(_key('session-idle-badge')).width,
            closeTo(beforeWidth, .1),
          );
          expect(find.text('${name}29:59'), findsOneWidget);
          await tester.tap(_key('check-client-updates'));
          await tester.pump();
          expect(updates, 1);
          await tester.tap(_key('session-idle-switch'));
          await tester.pump();
          expect(activity.idleEnabled, isFalse);
          expect(find.text('${name}꺼짐'), findsOneWidget);
          expect(
            tester.getRect(_key('workspace-account')).right,
            closeTo(size.width - 16, .1),
          );
          expect(tester.takeException(), isNull);
          await tester.pumpWidget(const SizedBox.shrink());
        },
      );
    }
  }

  for (final brightness in Brightness.values) {
    testWidgets(
      'server chooser scrolls all actions at 760 and 200% $brightness',
      (tester) async {
        await _fonts(tester);
        await _mount(
          tester,
          SignInScreen(
            onLogin: (_, _) async => SignInResult.rejected,
            serverOrigin: Uri.parse('https://cloud.example.com'),
            onServerChanged: (_) async {},
            loginMemory: TestLoginMemory(),
          ),
          size: const Size(760, 640),
          scale: 2,
          brightness: brightness,
        );
        await tester.pumpAndSettle();
        await tester.ensureVisible(_key('open-server-settings'));
        await tester.tap(_key('open-server-settings'));
        await tester.pumpAndSettle();
        expect(tester.takeException(), isNull);
        expect(_key('broker-scheme-https'), findsOneWidget);
        expect(_key('broker-scheme-http'), findsOneWidget);
        await tester.ensureVisible(_key('cancel-server-settings'));
        await tester.pumpAndSettle();
        expect(_key('cancel-server-settings').hitTestable(), findsOneWidget);
        expect(
          tester.getRect(_key('cancel-server-settings')).bottom,
          lessThanOrEqualTo(640),
        );
        await tester.tap(_key('cancel-server-settings'));
        await tester.pumpAndSettle();
        expect(_key('sign-in-id'), findsOneWidget);
        expect(_key('remember-password'), findsOneWidget);
        expect(tester.takeException(), isNull);
      },
    );
  }

  testWidgets(
    'compact preview and refresh retain a visible keyboard focus border',
    (tester) async {
      await _fonts(tester);
      final mouse = await tester.createGesture(kind: PointerDeviceKind.mouse);
      await mouse.addPointer(location: const Offset(1, 1));
      addTearDown(mouse.removePointer);
      for (final touch in [false, true]) {
        await _mount(
          tester,
          Row(
            children: [
              LauncherHeaderButton(
                key: const Key('refresh-desktops'),
                icon: Icons.refresh,
                tooltip: '새로고침',
                onPressed: () {},
                compactChrome: true,
                height: touch ? 48 : 36,
              ),
              LauncherViewMenu(
                controller: MenuController(),
                view: LauncherView.cards,
                showPreviews: true,
                onSelected: (_) {},
                onPreviews: (_) {},
                compactChrome: true,
              ),
            ],
          ),
          size: const Size(760, 640),
        );
        for (final target in ['refresh-desktops', 'desktop-previews']) {
          await tester.sendKeyEvent(LogicalKeyboardKey.tab);
          await tester.pump();
          final material = tester.widget<Material>(
            find
                .descendant(of: _key(target), matching: find.byType(Material))
                .first,
          );
          final shape = material.shape! as RoundedRectangleBorder;
          expect(
            shape.side.style,
            BorderStyle.solid,
            reason: '$target keeps focus for compact Chrome, touch=$touch',
          );
          expect(shape.side.width, greaterThanOrEqualTo(1.5));
        }
        await tester.pumpWidget(const SizedBox.shrink());
      }
    },
  );

  for (final scale in [1.0, 2.0]) {
    testWidgets(
      'login information footer has a real target and opens information at $scale',
      (tester) async {
        await _fonts(tester);
        await _mount(
          tester,
          SignInScreen(
            onLogin: (_, _) async => SignInResult.rejected,
            serverOrigin: Uri.parse('https://cloud.example.com'),
            onServerChanged: (_) async {},
            loginMemory: TestLoginMemory(),
          ),
          size: const Size(1280, 800),
          scale: scale,
        );
        await tester.pumpAndSettle();
        final footer = _key('login-app-info');
        await tester.ensureVisible(footer);
        await tester.pumpAndSettle();
        expect(footer.hitTestable(), findsOneWidget);
        expect(tester.getSize(footer).height, greaterThanOrEqualTo(32));
        expect(tester.getRect(footer).right, lessThanOrEqualTo(1280));
        expect(tester.getRect(footer).left, greaterThanOrEqualTo(0));
        await tester.tap(footer);
        await tester.pumpAndSettle();
        expect(find.byType(AppInfoDialog), findsOneWidget);
        expect(tester.takeException(), isNull);
      },
    );
  }
}
