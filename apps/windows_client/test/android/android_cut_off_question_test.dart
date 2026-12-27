// On a phone the question before a restart, a shutdown and a stop, and before
// 'Console 끊고 연결', says whose connection ends, and stays within the three
// lines of a dialog (docs/i18n.md) in both languages, in the app's own font.
import 'dart:io';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_app.dart';
import 'package:multitap_client/android/android_session_keepalive.dart';
import 'package:multitap_client/android/android_store.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/l10n/l10n.dart';

import '../cut_off_question_test.dart' show cutOffs, listed;
import '../helpers/pump_work.dart';
import 'android_launcher_test.dart' show FakeBroker, MemoryStore, mainButton;

const _pen = MethodChannel('multitap/pen-input');

class _Broker extends FakeBroker implements ConsoleTakeoverBrokerApi {
  _Broker(Map<String, dynamic> use)
    : super([BrokerDesktop.fromJson(listed(use))]);
  @override
  Future<int> endConsoles(String token, String desktopId) async {
    calls.add('endConsoles');
    return 1;
  }
}

Future<void> _tap(WidgetTester t, Finder target) async {
  await t.ensureVisible(target);
  await pumpWork(t);
  await t.tap(target);
  await pumpWork(t);
}

Future<_Broker> _signedIn(WidgetTester t, Map<String, dynamic> use) async {
  t.view.physicalSize = const Size(1080, 2400);
  t.view.devicePixelRatio = 3;
  addTearDown(t.view.resetPhysicalSize);
  addTearDown(t.view.resetDevicePixelRatio);
  MemoryStore(
    origin: 'https://vdi.example',
    username: 'tester',
    prefs: {'launcher.view': 'cards'},
  ).install();
  final broker = _Broker(use);
  await t.pumpWidget(
    AndroidVdiApp(key: UniqueKey(), apiFactory: (_) => broker),
  );
  await t.pumpAndSettle();
  await t.enterText(find.byKey(const Key('sign-in-password')), 'secret-pass');
  await _tap(t, find.byKey(const Key('login-submit')));
  return broker;
}

/// The lines [message] takes where it stands.
int _lines(WidgetTester t, Finder message) =>
    (t.getSize(message).height / (13.5 * 1.6)).round();

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  final messenger =
      TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
  setUp(() {
    messenger.setMockMethodCallHandler(_pen, (_) async => null);
    messenger.setMockMethodCallHandler(
      AndroidSessionKeepalive.channel,
      (call) async => call.method == 'start' ? true : null,
    );
  });
  tearDown(() {
    messenger.setMockMethodCallHandler(_pen, null);
    messenger.setMockMethodCallHandler(AndroidStore.channel, null);
    messenger.setMockMethodCallHandler(AndroidSessionKeepalive.channel, null);
  });

  for (final english in [false, true]) {
    testWidgets(
      'The questions say whose connection ends in three lines at most, in ${english ? 'English' : 'Korean'}',
      (t) async {
        await t.runAsync(() async {
          for (final weight in ['Regular', 'Medium', 'SemiBold', 'Bold']) {
            await (FontLoader('Pretendard')..addFont(
                  Future.value(
                    ByteData.sublistView(
                      File(
                        'assets/fonts/Pretendard-$weight.otf',
                      ).readAsBytesSync(),
                    ),
                  ),
                ))
                .load();
          }
        });
        if (english) {
          // Back to Korean in the next test's setUp (flutter_test_config).
          AppLanguageController.debugSystemLanguage = 'en';
          AppLanguageController.instance.debugReset();
        }
        for (final (what, use, korean, inEnglish) in cutOffs) {
          final broker = await _signedIn(t, use);
          final line = find.textContaining(english ? inEnglish : korean);
          for (final action in ['reboot', 'shutdown', 'stop']) {
            await _tap(t, find.byKey(const Key('desktop-power-pve-149')));
            await _tap(t, find.byKey(Key('power-$action-pve-149')));
            expect(line, findsOneWidget, reason: '$action over $what');
            expect(
              _lines(t, line),
              lessThanOrEqualTo(3),
              reason: '$action over $what',
            );
            await _tap(t, find.byKey(Key('cancel-power-$action-pve-149')));
          }
          if (use['consoleInUse'] == true) {
            await _tap(t, mainButton('pve-149'));
            expect(line, findsOneWidget, reason: 'Console 끊고 연결: $what');
            expect(_lines(t, line), lessThanOrEqualTo(3), reason: what);
            await _tap(t, find.text(english ? 'Cancel' : '취소'));
          }
          expect(
            broker.calls.where(
              (call) => call.startsWith('power') || call == 'endConsoles',
            ),
            isEmpty,
          );
          expect(t.takeException(), isNull);
          await t.pumpWidget(const SizedBox.shrink());
          await t.pumpAndSettle();
        }
      },
    );
  }

  testWidgets(
    'A frozen Windows somebody uses: whose connection ends and what may be lost, in three lines',
    (t) async {
      for (final english in [false, true]) {
        AppLanguageController.debugSystemLanguage = english ? 'en' : 'ko';
        AppLanguageController.instance.debugReset();
        await _signedIn(t, {
          ...cutOffs.first.$2,
          'status': 'offline',
          'canConnect': false,
          'host': {'connected': false},
          'vmState': 'host_lost',
          'vmStateReason': 'windows_not_responding',
          'powerCanCycle': true,
        });
        await _tap(t, find.byKey(const Key('desktop-power-pve-149')));
        await _tap(t, find.byKey(const Key('power-reboot-pve-149')));
        final message = find.text(
          english
              ? "hong.gildong's open connection will end.\n"
                    "If Windows doesn't shut down, its power is cut. "
                    'Unsaved work may be lost.'
              : '사용 중인 hong.gildong 님의 연결이 끊겨요.\n'
                    'Windows가 꺼지지 않으면 전원을 끊고 켜요. '
                    '저장하지 않은 작업은 사라질 수 있어요.',
        );
        expect(message, findsOneWidget);
        expect(_lines(t, message), lessThanOrEqualTo(3));
        await _tap(t, find.byKey(const Key('cancel-power-power-cycle-pve-149')));
        await t.pumpWidget(const SizedBox.shrink());
        await t.pumpAndSettle();
      }
    },
  );
}
