// The first start after the app's own update signs in once with the remembered
// password. Everything else leaves the sign-in screen as an ordinary start does.
import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/app.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/login_memory.dart';
import 'package:multitap_client/data/own_sign_in.dart';
import 'package:multitap_client/data/update_handoff.dart';
import 'package:multitap_client/ui/workspace_shell.dart';

import 'auth_flow_test.dart' show TestLoginMemory, fixtureOrigin;
import 'own_sign_in_test.dart' show Kept;
import 'pc_login_replacement_lifetime_test.dart' show AuthWatch, PolicyBroker;
import 'session_renewal_test.dart' show VirtualClock;

/// Signs in as the server does now, with an idle rule and its own clock.
class UpdatedBroker extends PolicyBroker {
  UpdatedBroker(super.clock);

  /// What an automatic sign-in meets, and whether its answer is held back.
  Object? failure;
  Completer<void>? held;
  final signedOut = <String>[];

  @override
  Future<BrokerSession> login(String name, String password) async {
    recoveries++;
    loggedInAs.add('$name:$password');
    await held?.future;
    if (failure case final failure?) throw failure;
    return _session('automatic-$recoveries', name);
  }

  @override
  Future<BrokerSession> loginInteractively(String name, String password) async {
    manual++;
    return _session('manual-$manual', name);
  }

  BrokerSession _session(String token, String name) => BrokerSession(
    token: token,
    expiresAt: clock.now.add(const Duration(hours: 12)),
    username: name,
    accountId: name,
    sessionAccess: SessionAccess(
      idleTimeout: const Duration(minutes: 30),
      warning: const Duration(minutes: 1),
      serverTime: clock.now,
      idleDeadline: clock.now.add(const Duration(minutes: 30)),
    ),
  );

  @override
  Future<void> logout(String token) async => signedOut.add(token);
}

const updated = UpdateHandoff(
  product: 'client',
  updated: true,
  fromVersion: '1.1.104',
  toVersion: '1.1.105',
);
const failed = UpdateHandoff(
  product: 'client',
  updated: false,
  fromVersion: '1.1.104',
  toVersion: '1.1.105',
  code: 'install_failed',
);

final submit = find.byKey(const Key('login-submit'));
final id = find.byKey(const Key('sign-in-id'));
final password = find.byKey(const Key('sign-in-password'));

String typed(WidgetTester t, Finder field) => t
    .widget<EditableText>(
      find.descendant(of: field, matching: find.byType(EditableText)),
    )
    .controller
    .text;

void main() {
  late VirtualClock clock;
  late UpdatedBroker api;
  late TestLoginMemory memory;
  late Kept kept;

  setUp(() async {
    clock = VirtualClock();
    api = UpdatedBroker(clock);
    memory = TestLoginMemory()
      ..entries[fixtureOrigin.origin] = const RememberedLogin(
        username: 'alice',
        password: 'secret-pass',
      );
    kept = Kept();
    // The run before this one was signed in when it closed for the update.
    await kept.open().remember(fixtureOrigin, 'alice', clock.now);
    UpdateNotices.instance.dismiss();
  });
  tearDown(UpdateNotices.instance.dismiss);

  Future<void> start(
    WidgetTester t, {
    UpdateHandoff? record = updated,
    OwnSignIn? own,
    AuthWatch? watch,
  }) async {
    t.view.physicalSize = const Size(1440, 900);
    t.view.devicePixelRatio = 1;
    addTearDown(t.view.resetPhysicalSize);
    addTearDown(t.view.resetDevicePixelRatio);
    // As main() does, before the first screen.
    if (record != null) UpdateNotices.instance.show(record);
    await t.pumpWidget(
      MultitapApp(
        key: UniqueKey(),
        api: api,
        serverOrigin: fixtureOrigin,
        loginMemory: memory,
        ownSignIn: own ?? kept.open(),
        clock: clock.call,
        desktopWatchFactory: (_, _) => watch ?? AuthWatch(),
      ),
    );
    await t.pump();
    await t.pump();
    await t.pump(const Duration(milliseconds: 400));
  }

  Future<void> signOut(WidgetTester t) async {
    t.widget<WorkspaceShell>(find.byType(WorkspaceShell)).onSignOut();
    await t.pumpAndSettle();
  }

  Future<void> finish(WidgetTester t) async {
    expect(t.takeException(), isNull);
    await t.pumpWidget(const SizedBox.shrink());
    await t.pump(const Duration(seconds: 10));
  }

  void atSignIn(WidgetTester t, {String secret = 'secret-pass'}) {
    expect(submit, findsOneWidget);
    expect(find.byType(WorkspaceShell), findsNothing);
    expect(typed(t, id), 'alice');
    expect(typed(t, password), secret);
    // Nobody asked, so nothing is said.
    expect(find.byKey(const Key('login-error')), findsNothing);
  }

  testWidgets('after the update the app is signed in again, and says it was updated', (
    t,
  ) async {
    await start(t);
    expect(find.byType(WorkspaceShell), findsOneWidget);
    expect(api.loggedInAs, ['alice:secret-pass']);
    expect(api.manual, 0, reason: 'nobody pressed anything');
    expect(find.byKey(const Key('update-notice')), findsOneWidget);
    expect(memory.passwordSaves, 0);
    expect(memory.entries[fixtureOrigin.origin]?.password, 'secret-pass');

    // Once: a sign-out stays signed out.
    await signOut(t);
    atSignIn(t);
    expect(api.recoveries, 1);
    await finish(t);
  });

  testWidgets('an ordinary start or a failed update signs nobody in', (t) async {
    for (final record in [null, failed]) {
      UpdateNotices.instance.dismiss();
      await start(t, record: record);
      atSignIn(t);
    }
    expect(api.recoveries, 0);
    await finish(t);
  });

  testWidgets('without 비밀번호 기억 nothing signs in', (t) async {
    memory.entries[fixtureOrigin.origin] = const RememberedLogin(
      username: 'alice',
    );
    await start(t);
    atSignIn(t, secret: '');
    expect(api.recoveries, 0);
    await finish(t);
  });

  testWidgets('a sign-in this PC did not make is nobody\'s to repeat', (t) async {
    kept.value = null;
    await start(t);
    atSignIn(t);
    // Another run of the app has it.
    await kept.open().remember(fixtureOrigin, 'alice', clock.now);
    await start(
      t,
      own: OwnSignIn(
        read: () async => kept.value,
        write: (next) async => kept.value = next,
        claim: () async => false,
      ),
    );
    atSignIn(t);
    expect(api.recoveries, 0);
    await finish(t);
  });

  testWidgets('signed out by hand before the update: it stays signed out', (
    t,
  ) async {
    await start(t, record: null);
    await t.tap(submit);
    await t.pumpAndSettle();
    await signOut(t);
    atSignIn(t);
    expect(kept.value, isEmpty);

    // The failure notice of an earlier try can start the update from here.
    await start(t);
    atSignIn(t);
    expect(api.recoveries, 0);
    await finish(t);
  });

  testWidgets('ended for want of input or from elsewhere: it stays signed out', (
    t,
  ) async {
    for (final reason in ['session_idle_timeout', 'pc_login_replaced']) {
      final watch = AuthWatch();
      await kept.open().remember(fixtureOrigin, 'alice', clock.now);
      UpdateNotices.instance.dismiss();
      await start(t, record: null, watch: watch);
      await t.tap(submit);
      await t.pumpAndSettle();
      expect(find.byType(WorkspaceShell), findsOneWidget);
      watch.terminal.add(reason);
      await t.pumpAndSettle();
      await start(t);
      atSignIn(t);
      expect(api.recoveries, 0, reason: reason);
    }
    await finish(t);
  });

  for (final (name, failure) in <(String, Object)>[
    ('no connection', const BrokerException('network_error')),
    ('no answer', TimeoutException('fixture')),
    (
      'a new password has to be set',
      const BrokerException('password_change_required', 428),
    ),
    (
      'another sign-in is there',
      const BrokerException('pc_login_requires_interaction', 409),
    ),
    (
      'the account is disabled',
      const BrokerException('invalid_credentials', 401, 'account_disabled'),
    ),
    (
      'the server wants the person',
      const BrokerException('session_reauthentication_required', 409),
    ),
    (
      'two-step sign-in',
      MfaRequiredException(
        MfaChallenge.fromJson({
          'protocol': 'mfa-v1',
          'challengeToken': 'a' * 43,
          'expiresAt': '2099-01-01T00:00:00Z',
          'methods': ['totp'],
        }, origin: fixtureOrigin),
      ),
    ),
  ]) {
    testWidgets('$name: the sign-in screen as it is, and the button works', (
      t,
    ) async {
      api.failure = failure;
      await start(t);
      atSignIn(t);
      expect(api.recoveries, 1);
      expect(memory.entries[fixtureOrigin.origin]?.password, 'secret-pass');
      if (failure is MfaRequiredException) {
        expect(failure.challenge.token, isEmpty);
      }
      await t.pump(const Duration(minutes: 2));
      expect(api.recoveries, 1, reason: 'once, not again and again');
      await t.tap(submit);
      await t.pumpAndSettle();
      expect(api.manual, 1);
      expect(find.byType(WorkspaceShell), findsOneWidget);
      await finish(t);
    });
  }

  for (final code in ['invalid_credentials', 'credentials_change_required']) {
    testWidgets('$code: the remembered password is forgotten', (t) async {
      api.failure = BrokerException(code, 401);
      await start(t);
      atSignIn(t);
      expect(api.recoveries, 1);
      expect(memory.entries[fixtureOrigin.origin]?.username, 'alice');
      expect(memory.entries[fixtureOrigin.origin]?.password, isNull);
      await finish(t);
    });
  }

  for (final (name, touch) in <(String, Future<void> Function(WidgetTester))>[
    ('another ID', (t) => t.enterText(id, 'bob')),
    ('a password', (t) => t.enterText(password, 'typed-pass')),
    ('비밀번호 기억', (t) => t.tap(find.byKey(const Key('remember-password')))),
    (
      'the server',
      (t) => t.tap(find.byKey(const Key('open-server-settings'))),
    ),
  ]) {
    testWidgets('a person who starts with $name wins', (t) async {
      api.held = Completer<void>();
      await start(t);
      expect(api.recoveries, 1);
      expect(submit, findsOneWidget);
      await touch(t);
      await t.pump(const Duration(milliseconds: 300));
      api.held!.complete();
      await t.pump();
      await t.pump(const Duration(milliseconds: 400));
      expect(find.byType(WorkspaceShell), findsNothing);
      expect(api.signedOut, ['automatic-1'], reason: 'nobody uses it');
      if (name == 'another ID') expect(typed(t, id), 'bob');
      if (name == 'a password') expect(typed(t, password), 'typed-pass');
      await finish(t);
    });
  }

  for (final fails in [false, true]) {
    testWidgets(
      fails
          ? '로그인 pressed meanwhile: its own sign-in follows one that fails'
          : '로그인 pressed meanwhile waits for the sign-in that is under way',
      (t) async {
        api.held = Completer<void>();
        if (fails) api.failure = const BrokerException('network_error');
        await start(t);
        await t.tap(submit);
        await t.pump();
        expect((api.recoveries, api.manual), (1, 0));
        api.held!.complete();
        await t.pumpAndSettle();
        expect((api.recoveries, api.manual), (1, fails ? 1 : 0));
        expect(find.byType(WorkspaceShell), findsOneWidget);
        expect(api.signedOut, isEmpty);
        await finish(t);
      },
    );
  }
}
