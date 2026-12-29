// both-devices-v1 in the Windows app: the line on the first screen while a
// phone or tablet is signed in with the same account, and its button.
// In-process fixtures only: no server, VM or installed app.
import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/app.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/l10n/l10n.dart';

import 'android/android_launcher_test.dart' show FakeBroker, vm;
import 'auth_flow_test.dart' show TestLoginMemory, fixtureOrigin;
import 'helpers/both_devices.dart';

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  setUpAll(loadProductFonts);
  tearDown(() => AppLanguageController.instance.select(AppLanguage.auto));

  final boundary = GlobalKey();
  final watches = <BothWatch>[];
  late TestLoginMemory memory;

  Future<void> signIn(WidgetTester t) async {
    await t.enterText(find.byKey(const Key('sign-in-id')), 'alice');
    await t.enterText(find.byKey(const Key('sign-in-password')), 'secret-pass');
    await t.tap(find.byKey(const Key('login-submit')));
    await t.pumpAndSettle();
  }

  Future<T> launcher<T extends BrokerApi>(
    WidgetTester t,
    T api, {
    Size size = const Size(1440, 900),
    double text = 1,
  }) async {
    watches.clear();
    memory = TestLoginMemory();
    t.view.physicalSize = const Size(1440, 900);
    t.view.devicePixelRatio = 1;
    addTearDown(t.view.reset);
    addTearDown(t.platformDispatcher.clearTextScaleFactorTestValue);
    await t.pumpWidget(
      RepaintBoundary(
        key: boundary,
        child: MultitapApp(
          api: api,
          serverOrigin: fixtureOrigin,
          loginMemory: memory,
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
    'the line is there while the phone is signed in, and its button signs it out after one question',
    (t) async {
      final api = await launcher(t, BothBroker());
      expect(otherLine, findsNothing);
      await say(t, {});
      expect(otherLine, findsNothing);
      await say(t, {OtherDevice.phone});
      expect(t.widget<Text>(otherText).data, '휴대폰·태블릿에서도 로그인 중');
      expect(
        find.descendant(
          of: otherButton,
          matching: find.text('휴대폰·태블릿 로그아웃'),
        ),
        findsOneWidget,
      );
      // Asked first; the answer no sends nothing.
      await t.tap(otherButton);
      await t.pumpAndSettle();
      expect(otherQuestion, findsOneWidget);
      expect(find.text('휴대폰·태블릿에서 로그아웃할까요?'), findsOneWidget);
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
      expect(find.text('휴대폰·태블릿에서 로그아웃했어요.'), findsOneWidget);
      // The desktops here stay as they are, and so does the sign-in.
      expect(find.byKey(const Key('workspace-account')), findsOneWidget);
      expect(api.calls.where((call) => call == 'logout'), isEmpty);
      await say(t, {OtherDevice.phone});
      expect(otherLine, findsOneWidget, reason: 'it signed in again');
      await done(t);
    },
  );

  testWidgets(
    'the channel can say that the phone is gone before the answer does',
    (t) async {
      final api = await launcher(t, BothBroker()..answer = Completer<int>());
      await say(t, {OtherDevice.phone});
      await t.tap(otherButton);
      await t.pumpAndSettle();
      await t.tap(otherConfirm);
      await t.pump();
      await t.pump(const Duration(milliseconds: 400));
      await say(t, {});
      expect(otherLine, findsNothing);
      api.answer!.complete(1);
      await t.pumpAndSettle();
      expect(find.text(l10n.signedOutPhone), findsOneWidget);
      // The next one can be pressed again.
      await say(t, {OtherDevice.phone});
      expect(t.widget<TextButton>(otherButton).onPressed, isNotNull);
      await done(t);
    },
  );

  testWidgets('a sign-out that failed is said, and can be asked for again', (
    t,
  ) async {
    final api = await launcher(t, BothBroker());
    await say(t, {OtherDevice.phone});
    api.failure = const BrokerException('network_error');
    await t.tap(otherButton);
    await t.pumpAndSettle();
    await t.tap(otherConfirm);
    await t.pumpAndSettle();
    expect(find.text(l10n.couldntSignOutPhone), findsOneWidget);
    expect(otherLine, findsOneWidget);
    expect(t.widget<Text>(otherText).data, '휴대폰·태블릿에서도 로그인 중');
    api.failure = null;
    await t.tap(otherButton);
    await t.pumpAndSettle();
    await t.tap(otherConfirm);
    await t.pumpAndSettle();
    expect(api.others, hasLength(2));
    expect(otherLine, findsNothing);
    expect(find.text(l10n.signedOutPhone), findsOneWidget);
    await done(t);
  });

  testWidgets(
    'signed out here meanwhile, the button says nothing of its own and the sign-in screen says why',
    (t) async {
      final api = await launcher(t, BothBroker());
      await say(t, {OtherDevice.phone});
      api.failure = const BrokerException('pc_login_replaced', 401);
      await t.tap(otherButton);
      await t.pumpAndSettle();
      await t.tap(otherConfirm);
      await t.pumpAndSettle();
      expect(find.text('다른 기기에서 로그아웃시켰어요.'), findsOneWidget);
      expect(find.text(l10n.couldntSignOutPhone), findsNothing);
      await t.tap(find.byKey(const ValueKey('session-end-ack')));
      await t.pumpAndSettle();
      expect(find.byKey(const Key('login-submit')), findsOneWidget);
      expect(find.text(l10n.couldntSignOutPhone), findsNothing);
      await done(t);
    },
  );

  testWidgets(
    'the phone signs this PC out: the sign-in screen says so, and nobody signs in again by themselves',
    (t) async {
      final api = await launcher(t, BothBroker());
      await say(t, {OtherDevice.phone});
      // The app has all it would need to undo it by itself.
      await memory.savePassword(fixtureOrigin, 'alice', 'secret-pass');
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
      await say(t, {OtherDevice.phone});
      expect(otherLine, findsOneWidget);
      await done(t);
    },
  );

  testWidgets(
    'the line stays while the window is away, and follows what the channel says when it is back',
    (t) async {
      await launcher(t, BothBroker());
      await say(t, {OtherDevice.phone});
      t.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
      t.binding.handleAppLifecycleStateChanged(AppLifecycleState.hidden);
      t.binding.handleAppLifecycleStateChanged(AppLifecycleState.paused);
      await t.pump(const Duration(seconds: 1));
      expect(watches.last.closed, isTrue);
      t.binding.handleAppLifecycleStateChanged(AppLifecycleState.hidden);
      t.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
      t.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
      await t.pumpAndSettle();
      expect(watches, hasLength(greaterThan(1)));
      expect(otherLine, findsOneWidget);
      await say(t, {});
      expect(otherLine, findsNothing);
      await done(t);
    },
  );

  testWidgets(
    'a server put back to a version without the button: the line goes with the first answer',
    (t) async {
      final api = await launcher(t, BothBroker());
      await say(t, {OtherDevice.phone});
      api.failure = const BrokerException('not_found', 404);
      await t.tap(otherButton);
      await t.pumpAndSettle();
      await t.tap(otherConfirm);
      await t.pumpAndSettle();
      expect(find.text(l10n.couldntSignOutPhone), findsOneWidget);
      expect(otherLine, findsNothing);
      expect(find.byKey(const Key('workspace-account')), findsOneWidget);
      await done(t);
    },
  );

  testWidgets('an app whose server cannot sign it out shows no such line', (
    t,
  ) async {
    await launcher(t, FakeBroker([vm()]));
    await say(t, {OtherDevice.phone});
    expect(find.byKey(const Key('workspace-account')), findsOneWidget);
    expect(otherLine, findsNothing);
    await done(t);
  });

  for (final language in [AppLanguage.ko, AppLanguage.en]) {
    for (final (name, size, text) in const [
      ('wide', Size(1440, 900), 1.0),
      ('small', Size(760, 560), 1.0),
      ('small-large', Size(760, 560), 2.0),
    ]) {
      testWidgets('name and button are in sight: $name, ${language.name}', (
        t,
      ) async {
        await AppLanguageController.instance.select(language);
        await launcher(t, BothBroker(), size: size, text: text);
        await say(t, {OtherDevice.phone});
        expect(
          t.widget<Text>(otherText).data,
          language == AppLanguage.ko
              ? '휴대폰·태블릿에서도 로그인 중'
              : 'Also signed in on a phone or tablet',
        );
        await bothDevicesPicture(t, boundary, 'win-$name-${language.name}');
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
        // Beside one another: the sentence is not far from its button.
        final gap = t.getRect(otherButton).left - t.getRect(otherText).right;
        if (text == 1) expect(gap, inInclusiveRange(8, 24));
        await t.tap(otherButton);
        await t.pumpAndSettle();
        await bothDevicesPicture(
          t,
          boundary,
          'win-$name-${language.name}-question',
        );
        expect(otherQuestion, findsOneWidget);
        await done(t);
      });
    }
  }
}
