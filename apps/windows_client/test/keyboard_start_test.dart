import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/app.dart';
import 'package:multitap_client/data/login_memory.dart';
import 'package:multitap_client/ui/keyboard_start.dart';
import 'package:multitap_client/ui/password_input_scope.dart';
import 'package:multitap_client/ui/sign_in_screen.dart';

import 'auth_flow_test.dart' show TestBroker, TestLoginMemory, fixtureOrigin;
import 'helpers/pump_work.dart';
import 'pc_login_replacement_lifetime_test.dart' show startApp;
import 'session_access_lifetime_test.dart' show IdleBroker;
import 'session_renewal_test.dart' show VirtualClock;

/// Signing in without a click: the owner signs in many times a day, and the
/// Windows app opened its sign-in with the keyboard nowhere.
final _windows = TargetPlatformVariant.only(TargetPlatform.windows);
final _id = find.byKey(const Key('sign-in-id'));
final _password = find.byKey(const Key('sign-in-password'));
final _ack = find.byKey(const ValueKey('session-end-ack'));

bool _typing(WidgetTester t, Finder field) =>
    field.evaluate().isNotEmpty &&
    t
        .widget<EditableText>(
          find.descendant(of: field, matching: find.byType(EditableText)),
        )
        .focusNode
        .hasPrimaryFocus;

String _text(WidgetTester t, Finder field) =>
    t.widget<TextField>(field).controller!.text;

/// Types over what is selected in the focused field, then Enter.
Future<void> _typeAndEnter(WidgetTester t, String text) async {
  t.testTextInput.enterText(text);
  await t.testTextInput.receiveAction(TextInputAction.done);
  await pumpWork(t);
}

TestLoginMemory _remembered({String? password}) => TestLoginMemory()
  ..entries[fixtureOrigin.origin] = RememberedLogin(
    username: 'alice',
    password: password,
  );

Future<void> _open(
  WidgetTester t,
  TestBroker broker, {
  LoginMemory memory = const NoopLoginMemory(),
  Uri? origin,
}) async {
  t.view.physicalSize = const Size(1440, 900);
  t.view.devicePixelRatio = 1;
  addTearDown(t.view.reset);
  await t.pumpWidget(
    MultitapApp(
      api: broker,
      serverOrigin: origin ?? fixtureOrigin,
      loginMemory: memory,
    ),
  );
  await t.pumpAndSettle();
}

/// In steps: a stage of the clean-up has three seconds, frames included.
Future<void> _idleSignOut(WidgetTester t, VirtualClock clock) async {
  await clock.advance(t, const Duration(seconds: 21));
  await clock.advance(t, const Duration(seconds: 10));
}

void main() {
  setUp(PasswordInputScope.debugReset);

  testWidgets('typing starts in the password when the ID is remembered, and '
      'in the ID when it is not', (t) async {
    final broker = TestBroker();
    await _open(t, broker, memory: _remembered());
    expect(_text(t, _id), 'alice');
    expect(_typing(t, _password), isTrue);
    await _typeAndEnter(t, 'secret-pass');
    expect(broker.lastPassword, 'secret-pass');
    expect(find.byType(SignInScreen), findsNothing);

    await t.pumpWidget(const SizedBox.shrink());
    await _open(t, TestBroker());
    expect(_typing(t, _id), isTrue);
    await t.pumpWidget(const SizedBox.shrink());
  }, variant: _windows);

  testWidgets('a wrong password is typed again without a click', (t) async {
    final broker = TestBroker()..rejectLogin = true;
    await _open(t, broker, memory: _remembered());
    await _typeAndEnter(t, 'wrong');
    expect(find.byKey(const Key('login-error')), findsOneWidget);
    expect(_text(t, _password), isEmpty);
    expect(_typing(t, _password), isTrue);
    broker.rejectLogin = false;
    await _typeAndEnter(t, 'secret-pass');
    expect(broker.logins, 2);
    expect(find.byType(SignInScreen), findsNothing);
  }, variant: _windows);

  testWidgets('Enter without a password leaves the keyboard in its field', (
    t,
  ) async {
    final broker = TestBroker();
    await _open(t, broker, memory: _remembered());
    await t.testTextInput.receiveAction(TextInputAction.done);
    await t.pumpAndSettle();
    expect(find.text('아이디와 비밀번호를 입력해 주세요.'), findsOneWidget);
    expect(_typing(t, _password), isTrue);
    await _typeAndEnter(t, 'secret-pass');
    expect(broker.logins, 1);
    expect(find.byType(SignInScreen), findsNothing);
  }, variant: _windows);

  testWidgets('a field the user is in already keeps the keyboard', (t) async {
    final held = Completer<RememberedLogin>();
    final memory = TestLoginMemory()..onLoad = (_) => held.future;
    await _open(t, TestBroker(), memory: memory);
    expect(_typing(t, _id), isFalse, reason: 'The saved ID is still read.');
    expect(_typing(t, _password), isFalse);
    await t.tap(_id);
    await t.pump();
    held.complete(const RememberedLogin(username: 'alice'));
    await t.pumpAndSettle();
    expect(_text(t, _id), 'alice');
    expect(_typing(t, _id), isTrue);
    expect(_typing(t, _password), isFalse);
  }, variant: _windows);

  testWidgets('a dialog over the sign-in keeps the keyboard until it closes', (
    t,
  ) async {
    final held = Completer<RememberedLogin>();
    final memory = TestLoginMemory()..onLoad = (_) => held.future;
    await _open(t, TestBroker(), memory: memory);
    await t.tap(find.byKey(const Key('login-app-info')));
    await t.pumpAndSettle();
    final dialog = FocusManager.instance.primaryFocus;
    held.complete(const RememberedLogin(username: 'alice'));
    await t.pumpAndSettle();
    expect(FocusManager.instance.primaryFocus, same(dialog));
    await t.sendKeyEvent(LogicalKeyboardKey.escape);
    await t.pumpAndSettle();
    expect(_typing(t, _password), isTrue);
  }, variant: _windows);

  testWidgets('a window behind another one takes the keyboard when it is in '
      'front', (t) async {
    addTearDown(
      () => t.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed),
    );
    t.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
    await _open(t, TestBroker(), memory: _remembered());
    expect(_typing(t, _password), isFalse);
    t.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
    await t.pumpAndSettle();
    expect(_typing(t, _password), isTrue);
  }, variant: _windows);

  testWidgets('closing the server address gives the keyboard back', (t) async {
    await _open(t, TestBroker(), memory: _remembered());
    await t.tap(find.byKey(const Key('open-server-settings')));
    await t.pumpAndSettle();
    expect(_typing(t, find.byKey(const Key('server-origin'))), isTrue);
    await t.tap(find.byKey(const Key('cancel-server-settings')));
    await t.pumpAndSettle();
    expect(_typing(t, _password), isTrue);
  }, variant: _windows);

  testWidgets('signed out while away: Enter, the password, Enter', (t) async {
    final clock = VirtualClock(), broker = IdleBroker(clock);
    final memory = TestLoginMemory();
    await startApp(t, broker, clock, memory);
    await _idleSignOut(t, clock);
    await t.pumpAndSettle();
    expect(t.widget<FilledButton>(_ack).onPressed, isNotNull);
    // What lies under the notice cannot take a key, and what was typed as it
    // came up does not answer it.
    expect(_typing(t, _password), isFalse);
    await t.sendKeyEvent(LogicalKeyboardKey.enter);
    await t.pump();
    expect(_ack, findsOneWidget);
    await t.pump(KeyboardStart.pause);
    await t.sendKeyEvent(LogicalKeyboardKey.enter);
    await t.pumpAndSettle();
    expect(_ack, findsNothing);
    expect(_typing(t, _password), isTrue);
    expect(_text(t, _password), 'secret-pass');
    expect(broker.manual, 1, reason: 'Nobody signed in yet.');
    await t.testTextInput.receiveAction(TextInputAction.done);
    await t.pumpAndSettle();
    expect(broker.manual, 2);
    expect(find.byKey(const Key('workspace-account')), findsOneWidget);
    await t.pumpWidget(const SizedBox.shrink());
  }, variant: _windows);

  testWidgets('signed out behind another window: 확인 has the keyboard once '
      'this one is in front', (t) async {
    addTearDown(
      () => t.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed),
    );
    final clock = VirtualClock(), broker = IdleBroker(clock);
    await startApp(t, broker, clock, TestLoginMemory());
    t.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
    await _idleSignOut(t, clock);
    await t.pumpAndSettle();
    final focus = Focus.of(
      t.element(find.descendant(of: _ack, matching: find.text('확인'))),
    );
    expect(focus.hasFocus, isFalse);
    t.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
    await t.pumpAndSettle();
    // What is typed as it comes to the front was meant for something else.
    expect(focus.hasFocus, isFalse);
    await t.pump(KeyboardStart.pause);
    await t.pump();
    expect(focus.hasPrimaryFocus, isTrue);
    await t.pumpWidget(const SizedBox.shrink());
  }, variant: _windows);

  // The fields are the Windows app's; a phone would open its keyboard over
  // the screen.
  testWidgets('a phone is not asked to type', (t) async {
    await _open(t, TestBroker(), memory: _remembered());
    expect(_typing(t, _password), isFalse);
    expect(_typing(t, _id), isFalse);
    expect(t.testTextInput.isVisible, isFalse);
  });
}
