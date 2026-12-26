import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/session_activity.dart';
import 'package:multitap_client/data/session_windows.dart';
import 'package:multitap_client/ui/app_theme.dart';
import 'package:multitap_client/ui/session_access_boundary.dart';

import 'auth_flow_test.dart' show TestLoginMemory;
import 'pc_login_replacement_lifetime_test.dart' show startApp;
import 'session_access_lifetime_test.dart' show IdleBroker;
import 'session_renewal_test.dart' show VirtualClock;

/// idle-notice-v1: the one-minute warning ends with the first movement of the
/// mouse, so the way to turn the auto sign-out off is shown after it.
class _SwitchBroker extends IdleBroker {
  _SwitchBroker(super.clock);
  final set = <bool>[];
  bool refuses = false;
  @override
  Future<SessionAccess> setIdleEnabled(String token, bool enabled) async {
    set.add(enabled);
    if (refuses) throw const BrokerException('server_error', 500);
    return super.setIdleEnabled(token, enabled);
  }
}

/// The app's own letters: a test's usual ones are as wide as they are high.
bool _fonts = false;
Future<void> _loadFonts(WidgetTester t) async {
  if (_fonts) return;
  await t.runAsync(() async {
    final text = FontLoader('Pretendard');
    for (final weight in ['Regular', 'Medium', 'SemiBold', 'Bold']) {
      text.addFont(rootBundle.load('assets/fonts/Pretendard-$weight.otf'));
    }
    await text.load();
  });
  _fonts = true;
}

Finder _key(String value) => find.byKey(Key(value));
String _said(WidgetTester t) =>
    t.widget<Text>(_key('idle-notice-text')).data!;

/// A policy as the server gives it: half a minute, a warning in its last ten
/// seconds.
SessionAccess _policy(VirtualClock clock, {bool on = true}) => SessionAccess(
  serverTime: clock.now,
  idleEnabled: on,
  idleDeadline: on ? clock.now.add(const Duration(seconds: 30)) : null,
  idleTimeout: const Duration(seconds: 30),
  warning: const Duration(seconds: 10),
);

void main() {
  testWidgets('coming back in the last seconds offers to turn it off', (
    t,
  ) async {
    final clock = VirtualClock(), broker = _SwitchBroker(clock);
    await startApp(t, broker, clock, TestLoginMemory());
    await clock.advance(t, const Duration(seconds: 21));
    expect(_key('idle-warning'), findsOneWidget);
    expect(_key('idle-notice'), findsNothing);
    // Any input is enough, as before: the warning is gone, the notice stays.
    await t.sendKeyEvent(LogicalKeyboardKey.shiftLeft);
    await t.pump();
    await t.pump();
    expect(_key('idle-warning'), findsNothing);
    expect(_said(t), '자동 로그아웃을 미뤘어요');
    await t.tap(_key('idle-notice-off'));
    await t.pumpAndSettle();
    expect(broker.set, [false]);
    expect(_said(t), '자동 로그아웃을 껐어요');
    expect(_key('idle-notice-off'), findsNothing);
    await clock.advance(t, const Duration(seconds: 5));
    expect(_key('idle-notice'), findsNothing);
    // It really is off: long after the old deadline nothing has ended.
    await clock.advance(t, const Duration(minutes: 5));
    expect(_key('workspace-account'), findsOneWidget);
    await t.pumpWidget(const SizedBox.shrink());
  });

  testWidgets('left alone it goes away; a server that refuses is told', (
    t,
  ) async {
    final clock = VirtualClock(), broker = _SwitchBroker(clock);
    await startApp(t, broker, clock, TestLoginMemory());
    Future<void> back() async {
      await clock.advance(t, const Duration(seconds: 21));
      await t.sendKeyEvent(LogicalKeyboardKey.shiftLeft);
      await t.pump();
      await t.pump();
    }

    await back();
    expect(_said(t), '자동 로그아웃을 미뤘어요');
    await clock.advance(t, const Duration(seconds: 11));
    expect(_key('idle-notice'), findsNothing);
    expect(broker.set, isEmpty);
    broker.refuses = true;
    await clock.advance(t, const Duration(seconds: 0));
    await back();
    if (_key('idle-notice').evaluate().isEmpty) await back();
    await t.tap(_key('idle-notice-off'));
    await t.pumpAndSettle();
    expect(broker.set, [false]);
    expect(_said(t), '자동 로그아웃 설정을 변경하지 못했어요. 잠시 후 다시 시도하세요.');
    // Tried again from the same place.
    broker.refuses = false;
    await t.tap(_key('idle-notice-off'));
    await t.pumpAndSettle();
    expect(broker.set, [false, false]);
    expect(_said(t), '자동 로그아웃을 껐어요');
    await t.pumpWidget(const SizedBox.shrink());
  });

  testWidgets('who was signed out is told where the switch is', (t) async {
    final clock = VirtualClock(), broker = _SwitchBroker(clock);
    await startApp(t, broker, clock, TestLoginMemory());
    await clock.advance(t, const Duration(seconds: 31));
    await t.pumpAndSettle();
    expect(find.text('오랫동안 입력이 없어 로그아웃됐어요.'), findsOneWidget);
    expect(find.text('끄려면 데스크톱 목록 위쪽의 자동 로그아웃을 누르세요.'), findsOneWidget);
    await t.pumpWidget(const SizedBox.shrink());
  });

  // A session window is another engine: it asks, and the launcher's policy is
  // the answer.
  testWidgets('a session window asks the launcher', (t) async {
    final clock = VirtualClock(),
        window = SessionActivity(clock: clock.call);
    var asked = 0;
    Completer<void> reply = Completer<void>()..complete();
    window.start(
      _policy(clock),
      owner: 'a' * 32,
      expiryAuthority: false,
      record: () async => null,
      onTerminal: (_) {},
      askIdleOff: () {
        ++asked;
        return reply.future;
      },
    );
    await clock.advance(t, const Duration(seconds: 21));
    expect(window.warning, isTrue);
    expect(window.idleNotice, isNull);
    window.acceptPolicy(_policy(clock));
    expect(window.idleNotice, IdleNotice.postponed);
    unawaited(window.turnIdleOff());
    unawaited(window.turnIdleOff());
    await t.pump();
    expect(asked, 1);
    expect(window.idleNotice, IdleNotice.turningOff);
    // The click itself is input too: a longer deadline is no answer.
    window.acceptPolicy(_policy(clock));
    expect(window.idleNotice, IdleNotice.turningOff);
    window.acceptPolicy(_policy(clock, on: false));
    expect(window.idleNotice, IdleNotice.turnedOff);
    await clock.advance(t, const Duration(seconds: 5));
    expect(window.idleNotice, isNull);

    // No answer, and a request that did not go out: nothing was changed, and it says so.
    for (final sent in [true, false]) {
      window.acceptPolicy(_policy(clock));
      await clock.advance(t, const Duration(seconds: 21));
      window.acceptPolicy(_policy(clock));
      reply = Completer<void>();
      unawaited(window.turnIdleOff());
      sent ? reply.complete() : reply.completeError(StateError('closed'));
      await t.pump();
      expect(
        window.idleNotice,
        sent ? IdleNotice.turningOff : IdleNotice.failed,
      );
      await clock.advance(t, const Duration(seconds: 9));
      // The server may still answer; it is not called a failure before that is over.
      expect(window.idleNotice, sent ? IdleNotice.turningOff : isNull);
      if (sent) {
        window.acceptPolicy(_policy(clock));
        await clock.advance(t, const Duration(seconds: 15));
        window.acceptPolicy(_policy(clock));
        await clock.advance(t, const Duration(seconds: 9));
      }
      expect(window.idleNotice, sent ? IdleNotice.failed : isNull);
      await clock.advance(t, const Duration(seconds: 7));
      expect(window.idleNotice, isNull);
    }

    // Signed out: nothing is left to say.
    window.acceptPolicy(_policy(clock));
    await clock.advance(t, const Duration(seconds: 21));
    window.acceptPolicy(_policy(clock));
    expect(window.idleNotice, IdleNotice.postponed);
    window.retire('session_idle_timeout');
    expect(window.idleNotice, isNull);
    window.dispose();
  });

  testWidgets('nothing is offered where it cannot be turned off', (t) async {
    final clock = VirtualClock(),
        window = SessionActivity(clock: clock.call);
    window.start(
      _policy(clock),
      record: () async => null,
      onTerminal: (_) {},
      expiryAuthority: false,
    );
    await clock.advance(t, const Duration(seconds: 21));
    window.acceptPolicy(_policy(clock));
    expect(window.idleNotice, isNull);
    await window.turnIdleOff();
    window.dispose();
  });

  testWidgets('the launcher hears its own windows only', (t) async {
    final owner = SessionWindows.newAuthenticationOwner();
    var off = 0;
    SessionWindows.listen();
    SessionWindows.observeAuthentication(owner, idleOff: () => ++off);
    addTearDown(() => SessionWindows.observeAuthentication(null));
    Future<void> event(Object? arguments) =>
        t.binding.defaultBinaryMessenger.handlePlatformMessage(
          SessionWindows.channel.name,
          SessionWindows.channel.codec.encodeMethodCall(
            MethodCall('authenticationEvent', arguments),
          ),
          (_) {},
        );
    await event({'owner': owner, 'kind': 'idleOff'});
    expect(off, 1);
    await event({'owner': 'b' * 32, 'kind': 'idleOff'});
    await event({'owner': owner, 'kind': 'human'});
    expect(off, 1);
  });

  // One line on a phone (docs/i18n.md), and no overflow with large text.
  for (final (width, scale) in [(360.0, 1.0), (320.0, 1.0), (360.0, 1.5)]) {
    testWidgets('the notice at $width px, text $scale', (t) async {
      await _loadFonts(t);
      t.view.physicalSize = Size(width, 700);
      t.view.devicePixelRatio = 1;
      addTearDown(t.view.reset);
      final clock = VirtualClock(),
          activity = SessionActivity(clock: clock.call);
      activity.start(
        _policy(clock),
        record: () async => null,
        onTerminal: (_) {},
        setIdle: (on) async => _policy(clock, on: on),
      );
      await t.pumpWidget(
        MaterialApp(
          theme: buildAppTheme(brightness: Brightness.dark),
          home: MediaQuery.withClampedTextScaling(
            minScaleFactor: scale,
            maxScaleFactor: scale,
            child: SessionAccessBoundary(
              controller: activity,
              child: const Scaffold(),
            ),
          ),
        ),
      );
      await clock.advance(t, const Duration(seconds: 21));
      activity.acceptPolicy(_policy(clock));
      await t.pump();
      expect(t.takeException(), isNull);
      final text = t.getSize(_key('idle-notice-text'));
      if (scale == 1) expect(text.height, lessThan(24), reason: 'one line');
      final card = t.getRect(_key('idle-notice'));
      expect(card.left, greaterThanOrEqualTo(16));
      expect(card.right, lessThanOrEqualTo(width - 16));
      await t.tap(_key('idle-notice-off'));
      await t.pump();
      await t.pump();
      expect(_said(t), '자동 로그아웃을 껐어요');
      await t.pumpWidget(const SizedBox.shrink());
      activity.dispose();
    });
  }
}
