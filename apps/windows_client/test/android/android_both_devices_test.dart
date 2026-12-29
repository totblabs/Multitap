// both-devices-v1 in the Android app: the line on the first screen while a PC
// is signed in with the same account, and its button. In-process fixtures
// only: no server, VM or device.
import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_app.dart';
import 'package:multitap_client/android/android_application.dart';
import 'package:multitap_client/android/android_store.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/l10n/l10n.dart';

import '../helpers/both_devices.dart';
import '../helpers/pump_work.dart';
import 'android_launcher_test.dart' show FakeBroker, MemoryStore, mainButton, vm;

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
  late MemoryStore store;

  Future<void> signIn(WidgetTester t) async {
    await t.enterText(
      find.byKey(const Key('sign-in-password')),
      'synthetic-password',
    );
    await t.ensureVisible(find.byKey(const Key('login-submit')));
    await t.tap(find.byKey(const Key('login-submit')));
    await pumpWork(t);
    await t.pumpAndSettle();
  }

  /// Signed in on a phone of this size, with the live channel up.
  Future<T> launcher<T extends BrokerApi>(
    WidgetTester t,
    T api, {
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
    store = MemoryStore(origin: 'https://vdi.example', username: 'tester')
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
    await signIn(t);
    t.view.physicalSize = size;
    t.platformDispatcher.textScaleFactorTestValue = text;
    await t.pumpAndSettle();
    return api;
  }

  Future<void> say(WidgetTester t, Set<OtherDevice> devices) async {
    watches.last.say(devices);
    await t.pumpAndSettle();
  }

  Future<void> done(WidgetTester t) async {
    expect(t.takeException(), isNull);
    await t.pumpWidget(const SizedBox.shrink());
    await t.pump(const Duration(seconds: 1));
  }

  testWidgets(
    'the line is there while the PC is signed in, and its button signs it out after one question',
    (t) async {
      final api = await launcher(t, BothBroker());
      expect(otherLine, findsNothing);
      await say(t, {});
      expect(otherLine, findsNothing);
      await say(t, {OtherDevice.pc});
      expect(t.widget<Text>(otherText).data, 'PC에서도 로그인 중');
      expect(
        find.descendant(of: otherButton, matching: find.text('PC 로그아웃')),
        findsOneWidget,
      );
      // Asked first; the answer no sends nothing.
      await t.tap(otherButton);
      await t.pumpAndSettle();
      expect(otherQuestion, findsOneWidget);
      expect(find.text('PC에서 로그아웃할까요?'), findsOneWidget);
      await t.tap(find.text('취소'));
      await t.pumpAndSettle();
      expect(api.others, isEmpty);
      expect(otherLine, findsOneWidget);
      // While the server's answer is awaited it says so, and waits.
      api.answer = Completer<int>();
      await t.tap(otherButton);
      await t.pumpAndSettle();
      await t.tap(otherConfirm);
      await t.pump();
      await t.pump(const Duration(milliseconds: 400));
      expect(api.others, ['synthetic-1']);
      expect(t.widget<Text>(otherText).data, l10n.signingOutNow);
      expect(t.widget<TextButton>(otherButton).onPressed, isNull);
      // It goes with the answer, without waiting for the live channel.
      api.answer!.complete(1);
      await t.pumpAndSettle();
      expect(otherLine, findsNothing);
      expect(find.text('PC에서 로그아웃했어요.'), findsOneWidget);
      // The sign-in here stays.
      expect(find.byType(AndroidHome), findsOneWidget);
      expect(find.byKey(const Key('login-submit')), findsNothing);
      expect(api.calls.where((call) => call == 'logout'), isEmpty);
      await say(t, {OtherDevice.pc});
      expect(otherLine, findsOneWidget, reason: 'it signed in again');
      await done(t);
    },
  );

  testWidgets('the channel can say that the PC is gone before the answer does', (
    t,
  ) async {
    final api = await launcher(t, BothBroker()..answer = Completer<int>());
    await say(t, {OtherDevice.pc});
    await t.tap(otherButton);
    await t.pumpAndSettle();
    await t.tap(otherConfirm);
    await t.pump();
    await t.pump(const Duration(milliseconds: 400));
    await say(t, {});
    expect(otherLine, findsNothing);
    api.answer!.complete(1);
    await t.pumpAndSettle();
    expect(find.text(l10n.signedOutPc), findsOneWidget);
    // The next one can be pressed again.
    await say(t, {OtherDevice.pc});
    expect(t.widget<TextButton>(otherButton).onPressed, isNotNull);
    await done(t);
  });

  testWidgets('a sign-out that failed is said, and can be asked for again', (
    t,
  ) async {
    final api = await launcher(t, BothBroker());
    await say(t, {OtherDevice.pc});
    api.failure = const BrokerException('network_error');
    await t.tap(otherButton);
    await t.pumpAndSettle();
    await t.tap(otherConfirm);
    await t.pumpAndSettle();
    expect(find.text(l10n.couldntSignOutPc), findsOneWidget);
    expect(t.widget<Text>(otherText).data, 'PC에서도 로그인 중');
    api.failure = null;
    await t.tap(otherButton);
    await t.pumpAndSettle();
    await t.tap(otherConfirm);
    await t.pumpAndSettle();
    expect(api.others, hasLength(2));
    expect(otherLine, findsNothing);
    expect(find.text(l10n.signedOutPc), findsOneWidget);
    await done(t);
  });

  testWidgets(
    'signed out here meanwhile, the button says nothing of its own and the end card says why',
    (t) async {
      final api = await launcher(t, BothBroker());
      await say(t, {OtherDevice.pc});
      api.failure = const BrokerException('pc_login_replaced', 401);
      await t.tap(otherButton);
      await t.pumpAndSettle();
      await t.tap(otherConfirm);
      await t.pumpAndSettle();
      expect(find.text('다른 기기에서 로그아웃시켰어요.'), findsOneWidget);
      expect(find.text(l10n.couldntSignOutPc), findsNothing);
      await t.tap(find.byKey(const ValueKey('session-end-ack')));
      await t.pumpAndSettle();
      expect(find.byKey(const Key('login-submit')), findsOneWidget);
      expect(find.text(l10n.couldntSignOutPc), findsNothing);
      await done(t);
    },
  );

  testWidgets(
    'the PC signs this phone out: the end card says so, and nobody signs in again by themselves',
    (t) async {
      final api = await launcher(t, BothBroker());
      await say(t, {OtherDevice.pc});
      // The app has all it would need to undo it by itself.
      store.password = 'synthetic-password';
      watches.last.end('pc_login_replaced');
      await t.pumpAndSettle();
      expect(find.text('다른 기기에서 로그아웃시켰어요.'), findsOneWidget);
      await t.tap(find.byKey(const ValueKey('session-end-ack')));
      await t.pumpAndSettle();
      expect(find.byKey(const Key('login-submit')), findsOneWidget);
      await t.pump(const Duration(minutes: 2));
      expect(api.signIns, 1);
      // The next sign-in begins without what the last one knew.
      await signIn(t);
      expect(api.signIns, 2);
      expect(otherLine, findsNothing);
      await say(t, {OtherDevice.pc});
      expect(otherLine, findsOneWidget);
      await done(t);
    },
  );

  testWidgets(
    'the line stays while the app is behind another, and follows what the channel says when it is back',
    (t) async {
      await launcher(t, BothBroker());
      await say(t, {OtherDevice.pc});
      for (final state in [
        AppLifecycleState.inactive,
        AppLifecycleState.hidden,
        AppLifecycleState.paused,
      ]) {
        t.binding.handleAppLifecycleStateChanged(state);
      }
      await t.pump(const Duration(seconds: 1));
      expect(watches.last.closed, isTrue);
      for (final state in [
        AppLifecycleState.hidden,
        AppLifecycleState.inactive,
        AppLifecycleState.resumed,
      ]) {
        t.binding.handleAppLifecycleStateChanged(state);
      }
      await t.pumpAndSettle();
      expect(watches, hasLength(greaterThan(1)));
      expect(otherLine, findsOneWidget);
      await say(t, {});
      expect(otherLine, findsNothing);
      await done(t);
    },
  );

  testWidgets('an app whose server cannot sign it out shows no such line', (
    t,
  ) async {
    await launcher(t, FakeBroker([vm()]));
    await say(t, {OtherDevice.pc});
    expect(find.byType(AndroidHome), findsOneWidget);
    expect(otherLine, findsNothing);
    await done(t);
  });

  testWidgets('a television reaches the button with its arrow keys', (t) async {
    final api = await launcher(
      t,
      BothBroker(),
      size: const Size(960, 540),
      television: true,
    );
    await say(t, {OtherDevice.pc});
    bool on(Finder text) => Focus.of(t.element(text)).hasPrimaryFocus;
    final button = find.text('PC 로그아웃'), all = find.text('전체');
    Future<void> press(LogicalKeyboardKey key) async {
      await t.sendKeyEvent(key);
      await t.pumpAndSettle();
    }

    // From the first control over it, and back up; from the desktop under it.
    Focus.of(t.element(all)).requestFocus();
    await t.pumpAndSettle();
    await press(LogicalKeyboardKey.arrowDown);
    expect(on(button), isTrue);
    await bothDevicesPicture(t, boundary, 'television');
    // The row itself never keeps the focus: nothing would show where it is.
    await press(LogicalKeyboardKey.arrowRight);
    expect(on(button), isTrue);
    await press(LogicalKeyboardKey.arrowDown);
    expect(on(button), isFalse);
    expect(FocusManager.instance.primaryFocus?.debugLabel, isNot('tv-row'));
    await press(LogicalKeyboardKey.arrowUp);
    expect(on(button), isTrue);
    await press(LogicalKeyboardKey.arrowUp);
    expect(on(button), isFalse);
    await press(LogicalKeyboardKey.arrowDown);
    expect(on(button), isTrue);
    await t.sendKeyEvent(LogicalKeyboardKey.select);
    await t.pumpAndSettle();
    expect(otherQuestion, findsOneWidget);
    await bothDevicesPicture(t, boundary, 'television-question');
    expect(api.others, isEmpty);
    await done(t);
  });

  testWidgets(
    'a television keeps its place on the button over a sign-out that failed, and finds another one after it worked',
    (t) async {
      final api = await launcher(
        t,
        BothBroker(),
        size: const Size(960, 540),
        television: true,
      );
      await say(t, {OtherDevice.pc});
      final button = find.descendant(
        of: otherButton,
        matching: find.text('PC 로그아웃'),
      );
      bool on() => Focus.of(t.element(button)).hasPrimaryFocus;
      Focus.of(t.element(find.text('전체'))).requestFocus();
      await t.pumpAndSettle();
      await t.sendKeyEvent(LogicalKeyboardKey.arrowDown);
      await t.pumpAndSettle();
      expect(on(), isTrue);
      Future<void> press({BrokerException? failure}) async {
        api.answer = Completer<int>();
        await t.sendKeyEvent(LogicalKeyboardKey.select);
        await t.pumpAndSettle();
        await t.tap(otherConfirm);
        // The question goes, and the button is grey while the answer is awaited.
        await t.pump();
        await t.pump(const Duration(milliseconds: 400));
        expect(t.widget<TextButton>(otherButton).onPressed, isNull);
        failure == null
            ? api.answer!.complete(1)
            : api.answer!.completeError(failure);
        await t.pumpAndSettle();
      }

      await press(failure: const BrokerException('network_error'));
      expect(find.text(l10n.couldntSignOutPc), findsOneWidget);
      expect(on(), isTrue, reason: '${FocusManager.instance.primaryFocus}');
      await press();
      expect(api.others, hasLength(2));
      expect(otherLine, findsNothing);
      final focus = FocusManager.instance.primaryFocus;
      expect(focus, isNot(isA<FocusScopeNode>()), reason: '$focus');
      expect(focus?.debugLabel, isNot('tv-row'));
      expect(focus?.context?.mounted, isTrue, reason: '$focus');
      await done(t);
    },
  );

  testWidgets(
    'a server put back to a version without the button: the line goes with the first answer',
    (t) async {
      final api = await launcher(t, BothBroker());
      await say(t, {OtherDevice.pc});
      api.failure = const BrokerException('not_found', 404);
      await t.tap(otherButton);
      await t.pumpAndSettle();
      await t.tap(otherConfirm);
      await t.pumpAndSettle();
      expect(find.text(l10n.couldntSignOutPc), findsOneWidget);
      expect(otherLine, findsNothing);
      await done(t);
    },
  );

  for (final language in [AppLanguage.ko, AppLanguage.en]) {
    for (final (name, size, text) in const [
      ('phone', Size(360, 800), 1.0),
      ('phone-large', Size(360, 800), 2.0),
      ('landscape', Size(800, 360), 1.0),
      ('landscape-large', Size(800, 360), 2.0),
      ('landscape-412', Size(915, 412), 1.0),
      ('tablet', Size(1280, 800), 1.0),
      ('fold', Size(690, 780), 1.0),
    ]) {
      testWidgets('name and button are in sight: $name, ${language.name}', (
        t,
      ) async {
        await launcher(
          t,
          BothBroker(),
          size: size,
          text: text,
          language: language,
        );
        final before = t.getRect(mainButton('pve-149'));
        await say(t, {OtherDevice.pc});
        expect(
          t.widget<Text>(otherText).data,
          language == AppLanguage.ko
              ? 'PC에서도 로그인 중'
              : 'Also signed in on a PC',
        );
        await bothDevicesPicture(t, boundary, '$name-${language.name}');
        final window = Offset.zero & size;
        for (final part in [otherText, otherButton]) {
          final rect = t.getRect(part);
          expect(window.contains(rect.topLeft), isTrue, reason: '$part $rect');
          expect(
            window.contains(rect.bottomRight),
            isTrue,
            reason: '$part $rect',
          );
        }
        expect(t.getSize(otherButton).height, greaterThanOrEqualTo(48));
        if (text == 1) {
          // One line of words, and beside one another.
          final words = t.getRect(otherText), press = t.getRect(otherButton);
          expect(words.height, lessThan(26));
          expect((words.center.dy - press.center.dy).abs(), lessThan(3));
          // The first desktop's button is still on the screen as it was.
          final now = t.getRect(mainButton('pve-149'));
          if (before.bottom <= size.height) {
            expect(
              now.center.dy,
              lessThan(size.height),
              reason: 'before $before now $now',
            );
          }
        }
        await t.tap(otherButton);
        await t.pumpAndSettle();
        await bothDevicesPicture(t, boundary, '$name-${language.name}-question');
        expect(otherQuestion, findsOneWidget);
        await done(t);
      });
    }
  }
}
