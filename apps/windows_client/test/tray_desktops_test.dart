// tray-desktops-v1: the desktops in the tray icon's menu, through the whole
// app. The menu itself is native (test/native/tray_smoke.cpp); here is what it
// is told and what a choice in it does.
import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/app.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/client_tray.dart';
import 'package:multitap_client/data/session_windows.dart';
import 'package:multitap_client/models/desktop_machine.dart';
import 'package:multitap_client/models/desktop_organize.dart';
import 'package:multitap_client/models/stream_options.dart';
import 'package:multitap_client/ui/remote_view.dart';

import 'auth_flow_test.dart' show TestBroker, TestLoginMemory, fixtureOrigin;
import 'helpers/stream_connect_consent.dart' show acceptStreamConnect;

class _Tray implements ClientTray, TrayDesktops {
  final shown = <List<TrayDesktop>>[];
  void Function(String desktopId)? choose;

  @override
  void attachDesktops(void Function(String desktopId) onChosen) =>
      choose = onChosen;
  @override
  Future<void> showDesktops(List<TrayDesktop> desktops) async =>
      shown.add(desktops);
  @override
  void attach(Future<void> Function() onHidden) {}
  @override
  Future<bool> balloon(String text) async => false;
  @override
  Future<bool> hasRemoteSessions() async => false;
  @override
  void dispose() {}
}

/// Counts the list reads, and can hold one back.
class _Broker extends TestBroker {
  int reads = 0;
  Completer<void>? answer;

  @override
  Future<List<BrokerDesktop>> desktops(String token) async {
    reads++;
    await answer?.future;
    return super.desktops(token);
  }
}

BrokerDesktop _desktop(
  String id,
  String name, {
  bool ready = true,
  bool off = false,
  bool favorite = false,
  DateTime? used,
  String kind = 'vm',
  bool approved = false,
}) => BrokerDesktop(
  id: id,
  name: name,
  kind: kind,
  description: '',
  os: 'Windows 11',
  status: ready && !off ? 'ready' : 'host_offline',
  canConnect: ready && !off,
  canStream: ready && !off,
  hostConnected: ready && !off,
  interactiveSession: ready && !off,
  virtualDisplayReady: ready && !off,
  localPcApproved: approved,
  monitors: const [
    RemoteMonitor(id: '0', width: 1920, height: 1080, primary: true),
  ],
  power: BrokerPowerSnapshot(state: off ? 'stopped' : 'running', stale: false),
  organize: DesktopOrganize(
    favorite: favorite,
    lastUsedAt: used,
    supported: true,
  ),
);

DesktopMachine _machine(
  String id, {
  bool favorite = false,
  DateTime? used,
  MachineKind kind = MachineKind.vm,
  bool approved = false,
  bool same = false,
  String? name,
}) => DesktopMachine(
  id: id,
  name: name ?? id,
  description: '',
  kind: kind,
  status: MachineStatus.ready,
  specification: '',
  accent: Colors.blue,
  localPcApproved: approved,
  samePc: same,
  organize: DesktopOrganize(
    favorite: favorite,
    lastUsedAt: used,
    supported: true,
  ),
);

final _confirm = find.byKey(const Key('connect-confirm-dialog'));

Future<void> _start(WidgetTester t, TestBroker api, _Tray tray) async {
  t.view.physicalSize = const Size(1440, 900);
  t.view.devicePixelRatio = 1;
  addTearDown(t.view.reset);
  await t.pumpWidget(
    MultitapApp(
      api: api,
      serverOrigin: fixtureOrigin,
      loginMemory: TestLoginMemory(),
      confirmExit: true,
      tray: tray,
    ),
  );
  await t.pumpAndSettle();
}

Future<void> _signIn(WidgetTester t) async {
  await t.enterText(find.byKey(const Key('sign-in-id')), 'alice');
  await t.enterText(find.byKey(const Key('sign-in-password')), 'secret-pass');
  await t.tap(find.byKey(const Key('login-submit')));
  await t.pumpAndSettle();
  expect(find.byKey(const Key('workspace-account')), findsOneWidget);
}

Future<void> _signOut(WidgetTester t) async {
  await t.tap(find.byKey(const Key('workspace-account')));
  await t.pumpAndSettle();
  await t.tap(find.byKey(const Key('sign-out')));
  await t.pumpAndSettle();
  final confirm = find.byKey(const Key('confirm-sign-out'));
  if (confirm.evaluate().isNotEmpty) {
    await t.tap(confirm);
    await t.pumpAndSettle();
  }
}

List<String> _names(List<TrayDesktop> rows) => [for (final row in rows) row.name];

void main() {
  final origin = Uri.parse('https://vdi.test');

  setUp(() {
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    for (final name in ['multitap/window', 'multitap/window/events', 'multitap/window/close']) {
      final channel = MethodChannel(name);
      messenger.setMockMethodCallHandler(
        channel,
        (call) async => name == 'multitap/window/close' ? true : null,
      );
      addTearDown(() => messenger.setMockMethodCallHandler(channel, null));
    }
  });

  group('which desktops the menu names', () {
    test('favourites as listed, then the ones used last, then the rest', () {
      final rows = trayDesktopsOf([
        _machine('a'),
        _machine('b', used: DateTime.utc(2026, 12, 1)),
        _machine('c', favorite: true),
        _machine('d', used: DateTime.utc(2026, 12, 20)),
        _machine('e'),
        _machine('f', favorite: true, used: DateTime.utc(2026, 12, 25)),
      ], origin);
      expect(_names(rows), ['c', 'f', 'd', 'b', 'a', 'e']);
      expect(rows.first.key, 'https://vdi.test|c');
      expect(rows.first.key, SessionWindows.keyOf(origin, 'c'));
    });

    test('at most eight; never this PC itself, an unapproved PC or an empty '
        'name', () {
      final rows = trayDesktopsOf([
        _machine('self', kind: MachineKind.pc, approved: true, same: true),
        _machine('new', kind: MachineKind.pc),
        _machine('blank', name: '  '),
        _machine('pc', kind: MachineKind.pc, approved: true),
        for (var i = 0; i < 12; i++) _machine('vm$i'),
      ], origin);
      expect(rows, hasLength(trayDesktopLimit));
      expect(_names(rows).take(2), ['pc', 'vm0']);
    });
  });

  testWidgets('the menu follows the sign-in and the list: nothing before it, '
      'nothing after signing out, and no call without a change', (t) async {
    final api = _Broker()
      ..assigned = [
        _desktop('one', '하나'),
        _desktop('two', '둘', favorite: true),
      ];
    final tray = _Tray();
    await _start(t, api, tray);
    expect(tray.shown, isEmpty);
    await _signIn(t);
    expect(tray.shown, hasLength(1));
    expect(_names(tray.shown.last), ['둘', '하나']);

    await t.tap(find.byKey(const Key('refresh-desktops')));
    await t.pumpAndSettle();
    expect(api.reads, greaterThan(1));
    expect(tray.shown, hasLength(1), reason: 'the same list is not sent again');

    api.assigned = [_desktop('one', '새 이름'), _desktop('two', '둘', favorite: true)];
    await t.tap(find.byKey(const Key('refresh-desktops')));
    await t.pumpAndSettle();
    expect(tray.shown, hasLength(2));
    expect(_names(tray.shown.last), ['둘', '새 이름']);

    await _signOut(t);
    expect(find.byKey(const Key('login-card')), findsOneWidget);
    expect(tray.shown.last, isEmpty);
    // A choice that was on its way does nothing on the sign-in screen.
    final reads = api.reads;
    tray.choose!('one');
    await t.pumpAndSettle();
    expect(api.reads, reads);
    expect(_confirm, findsNothing);
    expect(find.byType(SnackBar), findsNothing);
  });

  testWidgets('a choice reads the list and then asks that desktop\'s own '
      'question; only a yes connects', (t) async {
    final api = _Broker()..assigned = [_desktop('one', '하나'), _desktop('two', '둘')];
    final tray = _Tray();
    await _start(t, api, tray);
    await _signIn(t);
    final reads = api.reads;
    tray.choose!('two');
    await t.pumpAndSettle();
    expect(api.reads, reads + 1);
    expect(_confirm, findsOneWidget);
    expect(find.text('둘에 연결할까요?'), findsOneWidget);
    expect(api.connects, 0);

    // The same desktop again: its question is there already.
    tray.choose!('two');
    await t.pumpAndSettle();
    expect(_confirm, findsOneWidget);
    expect(find.byType(SnackBar), findsNothing);
    // Another one: said, and the question on screen stays.
    tray.choose!('one');
    await t.pumpAndSettle();
    expect(find.text('둘에 연결할까요?'), findsOneWidget);
    expect(find.text('열려 있는 창을 닫고 다시 골라 주세요'), findsOneWidget);

    await t.tap(find.byKey(const Key('cancel-connect-two')));
    await t.pumpAndSettle();
    expect(api.connects, 0);
    tray.choose!('two');
    await t.pumpAndSettle();
    await acceptStreamConnect(t, 'two');
    // The remote screen, on its way to that desktop.
    expect(t.widget<RemoteView>(find.byType(RemoteView)).machine.id, 'two');
    await t.pumpWidget(const SizedBox.shrink());
    await t.pump(const Duration(seconds: 10));
  });

  testWidgets('the state is the one of the new list: a desktop that has gone '
      'off meanwhile offers 켜기, one that is no longer assigned is said', (
    t,
  ) async {
    final api = _Broker()..assigned = [_desktop('one', '하나'), _desktop('two', '둘')];
    final tray = _Tray();
    await _start(t, api, tray);
    await _signIn(t);
    api.assigned = [_desktop('one', '하나', off: true)];
    tray.choose!('one');
    await t.pumpAndSettle();
    expect(_confirm, findsNothing);
    expect(find.byType(Dialog), findsWidgets);
    expect(find.textContaining('켜'), findsWidgets);
    expect(api.connects, 0);
    await t.sendKeyEvent(LogicalKeyboardKey.escape);
    await t.pumpAndSettle();

    tray.choose!('two');
    await t.pumpAndSettle();
    expect(_confirm, findsNothing);
    expect(
      find.text('연결 준비 상태가 바뀌었어요. 목록을 다시 확인하세요.'),
      findsOneWidget,
    );
  });

  testWidgets('a desktop that cannot be connected to now shows why', (t) async {
    final api = _Broker()..assigned = [_desktop('one', '하나', ready: false)];
    final tray = _Tray();
    await _start(t, api, tray);
    await _signIn(t);
    tray.choose!('one');
    await t.pumpAndSettle();
    expect(_confirm, findsNothing);
    expect(find.byType(Dialog), findsWidgets);
    expect(api.connects, 0);
  });

  testWidgets('a server that does not answer holds the question at most 3 s', (
    t,
  ) async {
    final api = _Broker()..assigned = [_desktop('one', '하나')];
    final tray = _Tray();
    await _start(t, api, tray);
    await _signIn(t);
    api.answer = Completer<void>();
    tray.choose!('one');
    await t.pump(const Duration(milliseconds: 2900));
    expect(_confirm, findsNothing);
    await t.pump(const Duration(milliseconds: 200));
    await t.pump(const Duration(milliseconds: 400));
    expect(_confirm, findsOneWidget);
    api.answer!.complete();
    await t.pumpAndSettle();
    expect(_confirm, findsOneWidget);
  });

  testWidgets('of two choices in a row the last one counts', (t) async {
    final api = _Broker()..assigned = [_desktop('one', '하나'), _desktop('two', '둘')];
    final tray = _Tray();
    await _start(t, api, tray);
    await _signIn(t);
    tray.choose!('one');
    tray.choose!('two');
    await t.pumpAndSettle();
    expect(find.text('둘에 연결할까요?'), findsOneWidget);
    expect(find.byType(SnackBar), findsNothing);
  });

  testWidgets('through the native channel: the rows as the menu reads them, '
      'and its choice', (t) async {
    final calls = <MethodCall>[];
    const channel = MethodChannel('multitap/tray');
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(channel, (call) async {
      calls.add(call);
      return null;
    });
    addTearDown(() => messenger.setMockMethodCallHandler(channel, null));
    final tray = NativeClientTray();
    final chosen = <String>[];
    var hidden = 0;
    tray.attachDesktops(chosen.add);
    await tray.showDesktops(const [TrayDesktop(id: 'a', key: 'k', name: 'n')]);
    expect(calls, isEmpty, reason: 'before the app shell listens');
    tray.attach(() async => hidden++);
    await tray.showDesktops(const [
      TrayDesktop(id: 'one', key: 'https://vdi.test|one', name: '하나'),
    ]);
    await tray.showDesktops(const []);
    expect([for (final call in calls) call.method], ['desktops', 'desktops']);
    expect(calls.first.arguments, [
      {'id': 'one', 'key': 'https://vdi.test|one', 'name': '하나'},
    ]);
    expect(calls.last.arguments, isEmpty);

    Future<void> native(String method, [Object? arguments]) async {
      await messenger.handlePlatformMessage(
        'multitap/tray',
        const StandardMethodCodec().encodeMethodCall(MethodCall(method, arguments)),
        (_) {},
      );
    }

    await native('desktop', 'one');
    await native('desktop', '');
    await native('desktop', 3);
    await native('hidden');
    expect((chosen.join(), hidden), ('one', 1));
    tray.dispose();
    await native('desktop', 'one');
    await tray.showDesktops(const []);
    expect((chosen.length, calls.length), (1, 2));
  });
}
