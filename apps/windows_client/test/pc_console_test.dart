// The Console of a locked 로컬 PC: a PC has no Proxmox console, so its own Host
// serves the lock screen to the same page, and the broker names the page's
// protocol for a PC only while Windows is locked there. The Windows app, over
// a fake broker; nothing here reaches a PC. Android's side is in
// test/android/android_console_launcher_test.dart.
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/app.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/console_browser.dart';
import 'package:multitap_client/data/desktop_mapping.dart';
import 'package:multitap_client/data/login_memory.dart';
import 'package:multitap_client/data/session_windows.dart';
import 'package:multitap_client/models/desktop_machine.dart';
import 'package:multitap_client/models/stream_options.dart';
import 'package:multitap_client/models/stream_preparation.dart';
import 'package:multitap_client/ui/app_theme.dart';
import 'package:multitap_client/ui/desktop_readiness.dart';
import 'package:multitap_client/ui/readiness_dialog.dart';
import 'package:multitap_client/ui/workspace_shell.dart';

import 'auth_flow_test.dart' show TestLoginMemory;
import 'console_browser_test.dart' show BrowserFixtureBroker, origin;
import 'helpers/pump_work.dart';

const _id = 'pc-a1234567-89ab-cdef-8123-0123456789ab';
const _offer = 'console-webview-v1';

/// A connected local PC as the broker lists it. [reason] is what its Host says
/// of Windows; null: ready to stream. [offer] is the Console page's protocol.
Map<String, dynamic> _pcJson({
  Object? offer = _offer,
  String? reason = 'windows_session_locked',
  bool approved = true,
  bool inUse = false,
  Object? activeConsole,
  String kind = 'pc',
  String id = _id,
}) => {
  'id': id,
  'name': 'TOWER-PC',
  'kind': kind,
  'description': '',
  'os': 'Windows',
  'status': 'ready',
  'canConnect': reason == null && !inUse,
  'localPcApproved': approved,
  'consoleWebViewProtocol': ?offer,
  if (inUse) 'consoleInUse': true,
  'activeConsole': ?activeConsole,
  if (reason != 'no_interactive_session')
    'consolePreparation': {
      'supported': true,
      'available': false,
      'busy': false,
      'reason': reason ?? 'console_ready',
    },
  'host': {
    'connected': true,
    'capabilities': {
      'interactiveSession': reason == null,
      'virtualDisplayReady': reason == null,
      if (reason == 'no_interactive_session') 'viewportFailureReason': reason,
    },
  },
  'pcPower': {
    'protocol': 'pc-power-v1',
    'actions': ['shutdown', 'reboot'],
    'wake': true,
    'busy': false,
  },
};

BrokerDesktop _pc({
  Object? offer = _offer,
  String? reason = 'windows_session_locked',
  bool approved = true,
  bool inUse = false,
  Object? activeConsole,
}) => BrokerDesktop.fromJson(
  _pcJson(
    offer: offer,
    reason: reason,
    approved: approved,
    inUse: inUse,
    activeConsole: activeConsole,
  ),
);

DesktopReadiness _readiness(BrokerDesktop desktop) =>
    DesktopReadiness.of(machineFromBroker(desktop), consoleRecovery: true);

class _Launcher {
  _Launcher(this.machines);
  List<DesktopMachine> machines;
  final consoles = <String>[], opened = <String>[], ended = <String>[];
  int refreshes = 0;

  Widget build() => MaterialApp(
    theme: buildAppTheme(),
    home: WorkspaceShell(
      onSignOut: () {},
      onRefresh: _refresh,
      displayName: 'alice',
      serverOrigin: 'https://fixture.invalid',
      machines: machines,
      onConnect: _connect,
      onPower: _power,
      onOpenConsole: _console,
      onOpenWindow: _window,
      onEndConsoles: _end,
    ),
  );
  // The same functions on every build: the shell drops its waits when these
  // change between builds.
  void _refresh() => refreshes++;
  Future<void> _power(String _, String _) async {}
  static Future<Never> _connect(
    String _, {
    StreamOptions options = const StreamOptions(),
  }) async => throw StateError('detached windows only');
  Future<SessionWindowOpenResult?> _console(DesktopMachine machine) async {
    consoles.add(machine.id);
    return null;
  }

  Future<SessionWindowOpenResult?> _window(
    DesktopMachine machine,
    Object _,
    StreamOptions _,
  ) async {
    opened.add(machine.id);
    return const SessionWindowOpenResult(opened: true);
  }

  Future<void> _end(String id) async => ended.add(id);
}

Future<_Launcher> _show(WidgetTester t, BrokerDesktop desktop) async {
  t.view.physicalSize = const Size(1366, 768);
  t.view.devicePixelRatio = 1;
  addTearDown(t.view.reset);
  final launcher = _Launcher([machineFromBroker(desktop)]);
  await t.pumpWidget(launcher.build());
  await pumpWork(t);
  return launcher;
}

Future<void> _list(
  WidgetTester t,
  _Launcher launcher,
  BrokerDesktop desktop,
) async {
  launcher.machines = [machineFromBroker(desktop)];
  await t.pumpWidget(launcher.build());
  await pumpWork(t);
}

Future<void> _tap(WidgetTester t, String key) async {
  final target = find.byKey(Key(key));
  await t.ensureVisible(target);
  await t.tap(target);
  await pumpWork(t);
}

const _main = Key('attention-$_id'), _arrow = Key('stream-modes-$_id');
const _row = Key('emergency-console-$_id');

Finder _mainLabel(String text) =>
    find.descendant(of: find.byKey(_main), matching: find.text(text));

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();

  test('the offer of a PC is taken as it is, and anything else is none', () {
    final offered = _pc();
    expect(offered.consoleWebViewSupported, isTrue);
    expect(offered.browserConsoleSupported, isFalse);
    final machine = machineFromBroker(offered);
    expect(machine.streamPreparation, StreamPreparation.locked);
    expect(machine.canOpenConsole, isTrue);
    expect(machine.browserConsoleSupported, isFalse);
    for (final copy in [
      machine.withPower(
        state: 'running',
        checkedAt: null,
        stale: false,
        busy: false,
      ),
      machine.withDisplay(machine.display),
      machine.withResources(machine.resources),
      machine.withOrganize(machine.organize),
      machine.withHostUpdate(machine.hostUpdate),
    ]) {
      expect(copy.canOpenConsole, isTrue);
    }
    for (final other in <Object?>[
      null,
      'console-webview-v2',
      'console-browser-v1',
      true,
      1,
      [_offer],
    ]) {
      final desktop = _pc(offer: other);
      expect(desktop.consoleWebViewSupported, isFalse, reason: '$other');
      expect(machineFromBroker(desktop).canOpenConsole, isFalse);
    }
    // Nobody approved it: nothing of it is offered.
    expect(_pc(approved: false).consoleWebViewSupported, isFalse);
    expect(
      machineFromBroker(_pc(approved: false)).canOpenConsole,
      isFalse,
    );
    // A VM has its Console with and without the page, as before; opening it
    // says what is missing.
    for (final offer in [_offer, null]) {
      final vm = BrokerDesktop.fromJson(
        _pcJson(kind: 'vm', id: 'pve-149', offer: offer),
      );
      expect(vm.consoleWebViewSupported, offer != null);
      expect(machineFromBroker(vm).canOpenConsole, isTrue);
    }
  });

  test('a PC without the page is refused in its own words', () {
    final server = Uri.parse('https://fixture.invalid');
    Matcher refused(String code) =>
        throwsA(isA<BrokerException>().having((e) => e.code, 'code', code));
    expect(
      () => ConsoleBrowser.requireSupport(server, supported: false, pc: true),
      refused('console_pc_unavailable'),
    );
    expect(
      () => ConsoleBrowser.requireSupport(server, supported: false),
      refused('console_webview_update_required'),
    );
    ConsoleBrowser.requireSupport(server, supported: true, pc: true);
    expect(
      const BrokerException('console_pc_unavailable').message,
      '지금은 Console을 열 수 없어요.\n목록에서 데스크톱 상태를 확인하세요.',
    );
  });

  test('a locked PC leads to the Console only while the broker offers it', () {
    final offered = _readiness(_pc());
    expect(offered.phase, TilePhase.attention);
    expect(offered.headline, 'Windows가 잠겨 있어요');
    expect(offered.detail, 'Console에서 잠금을 해제하세요.');
    expect(offered.primary, ReadinessAction.console);

    // An older broker or Host: as before.
    final before = _readiness(_pc(offer: null));
    expect(before.phase, TilePhase.attention);
    expect(before.primary, ReadinessAction.refresh);
    expect(before.headline, 'Windows가 잠겨 있어요');
    expect(before.detail, isNot(contains('Console')));

    // The Host says no more than that Windows takes no stream: the offer
    // itself says that it is locked.
    final session = _readiness(_pc(reason: 'no_interactive_session'));
    expect(session.headline, 'Windows가 잠겨 있어요');
    expect(session.primary, ReadinessAction.console);
    expect(
      _readiness(_pc(reason: 'no_interactive_session', offer: null)).primary,
      ReadinessAction.refresh,
    );
    // What only a restart mends keeps its restart.
    expect(
      _readiness(_pc(reason: 'reboot_required')).primary,
      ReadinessAction.reboot,
    );
  });

  test('a signed-out PC never offers the Console', () {
    for (final offer in [_offer, null]) {
      final desktop = _pc(reason: 'windows_login_required', offer: offer);
      final machine = machineFromBroker(desktop);
      expect(machine.streamPreparation, StreamPreparation.login);
      expect(desktop.consoleWebViewSupported, isFalse);
      expect(machine.canOpenConsole, isFalse);
      final readiness = _readiness(desktop);
      expect(readiness.primary, ReadinessAction.refresh);
      expect(readiness.detail, isNot(contains('Console')));
    }
  });

  test('a PC whose Console is open offers to end it', () {
    final held = _pc(inUse: true, activeConsole: {'mine': false, 'account': 'bob'});
    final machine = machineFromBroker(held);
    expect(machine.consoleInUse, isTrue);
    expect(machine.isReady, isFalse);
    expect(machine.cutsOff, 'bob 님의 Console 연결이 끊겨요.');
    final readiness = _readiness(held);
    expect(readiness.headline, 'Console에서 사용 중이에요');
    expect(readiness.detail, 'Console을 끊고 스트리밍으로 연결할 수 있어요.');
    expect(readiness.primary, ReadinessAction.releaseConsole);
  });

  testWidgets(
    'the main button of a locked PC and its menu open the Console after one question; the power menu keeps 다시 시작',
    (t) async {
      final launcher = await _show(t, _pc());
      expect(_mainLabel('Console로 열기'), findsOneWidget);
      await t.tap(find.byKey(_main));
      await pumpWork(t);
      expect(launcher.consoles, isEmpty);
      expect(find.text('Console로 열까요?'), findsOneWidget);
      expect(
        find.text('앱 안에서 Windows 잠금 화면을 열어요.\n잠금을 해제하면 연결할 수 있어요.'),
        findsOneWidget,
      );
      await t.tap(find.text('취소'));
      await pumpWork(t);
      expect(launcher.consoles, isEmpty);

      await _tap(t, 'stream-modes-$_id');
      await t.tap(find.byKey(_row));
      await pumpWork(t);
      await t.tap(find.text('Console로 열기').last);
      await pumpWork(t);
      expect(launcher.consoles, [_id]);
      expect(launcher.opened, isEmpty);

      await _tap(t, 'desktop-power-$_id');
      for (final action in ['reboot', 'shutdown']) {
        expect(
          t
              .widget<MenuItemButton>(find.byKey(Key('power-$action-$_id')))
              .onPressed,
          isNotNull,
          reason: action,
        );
      }
      await t.sendKeyEvent(LogicalKeyboardKey.escape);
      await pumpWork(t);

      // Unlocked there: the tile connects.
      await _list(t, launcher, _pc(offer: null, reason: null));
      expect(find.byKey(_main), findsNothing);
      expect(find.byKey(const Key('open-$_id')), findsOneWidget);
      await _tap(t, 'stream-modes-$_id');
      expect(find.byKey(_row), findsNothing);
      expect(t.takeException(), isNull);
    },
  );

  for (final (name, desktop) in [
    ('a locked PC of an older server', _pc(offer: null)),
    ('a signed-out PC', _pc(reason: 'windows_login_required')),
    ('an unapproved PC', _pc(approved: false)),
  ]) {
    testWidgets('$name keeps 새로고침 and has no Console anywhere', (t) async {
      final launcher = await _show(t, desktop);
      expect(_mainLabel('새로고침'), findsOneWidget);
      expect(find.byKey(_arrow), findsNothing);
      await t.tap(find.byKey(_main));
      await pumpWork(t);
      expect(launcher.refreshes, 1);
      expect(launcher.consoles, isEmpty);
      expect(find.textContaining('Console'), findsNothing);
      expect(t.takeException(), isNull);
    });
  }

  testWidgets(
    'a PC unlocked while the question is open says so instead of opening the Console',
    (t) async {
      final launcher = await _show(t, _pc());
      await t.tap(find.byKey(_main));
      await pumpWork(t);
      await _list(t, launcher, _pc(offer: null, reason: null));
      await t.tap(find.text('Console로 열기').last);
      await pumpWork(t);
      expect(launcher.consoles, isEmpty);
      expect(find.textContaining('지금은 Console을 열 수 없어요.'), findsOneWidget);
      expect(t.takeException(), isNull);
    },
  );

  testWidgets(
    'Console 끊고 연결 on a PC names whose Console ends, then connects once Windows takes a stream',
    (t) async {
      final launcher = await _show(
        t,
        _pc(inUse: true, activeConsole: {'mine': true}),
      );
      expect(_mainLabel('Console 끊고 연결'), findsOneWidget);
      await t.tap(find.byKey(_main));
      await pumpWork(t);
      expect(find.textContaining('지금 열려 있는 내 Console 연결이 끊겨요.'), findsOneWidget);
      await _tap(t, 'confirm-end-console-$_id');
      expect(launcher.ended, [_id]);
      expect(find.byKey(const Key('cancel-start-$_id')), findsOneWidget);
      expect(launcher.opened, isEmpty);
      await _list(t, launcher, _pc(offer: null, reason: null));
      await t.pump();
      expect(launcher.opened, [_id]);
      expect(t.takeException(), isNull);
    },
  );

  testWidgets(
    'Console 끊고 연결 on a PC that is still locked stops waiting, and the tile leads to the Console',
    (t) async {
      final launcher = await _show(t, _pc(inUse: true));
      await t.tap(find.byKey(_main));
      await pumpWork(t);
      await _tap(t, 'confirm-end-console-$_id');
      await _list(t, launcher, _pc());
      expect(find.byKey(const Key('cancel-start-$_id')), findsNothing);
      expect(_mainLabel('Console로 열기'), findsOneWidget);
      expect(launcher.opened, isEmpty);
      expect(t.takeException(), isNull);
    },
  );

  testWidgets('the checklist of a locked PC shows without an error', (t) async {
    await _show(t, _pc());
    await _tap(t, 'stream-state-$_id');
    expect(find.byType(ReadinessDialog), findsOneWidget);
    expect(find.text('Console에서 잠금을 해제하세요.'), findsWidgets);
    expect(t.takeException(), isNull);
  });

  group('the whole app', () {
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    const window = MethodChannel('multitap/window');
    final opened = <Map>[];
    setUp(() {
      opened.clear();
      messenger.setMockMethodCallHandler(window, (call) async {
        if (call.method != 'openConsoleWebView') return null;
        opened.add(call.arguments as Map);
        return true;
      });
    });
    tearDown(() => messenger.setMockMethodCallHandler(window, null));

    Future<BrowserFixtureBroker> signedIn(WidgetTester t) async {
      t.view.physicalSize = const Size(1366, 768);
      t.view.devicePixelRatio = 1;
      addTearDown(t.view.reset);
      final broker = BrowserFixtureBroker()..assigned = [_pc()];
      await t.pumpWidget(
        MultitapApp(
          api: broker,
          serverOrigin: origin,
          loginMemory: TestLoginMemory()
            ..entries[origin.origin] = const RememberedLogin(
              username: 'alice',
              password: 'fixture',
            ),
        ),
      );
      await pumpWork(t);
      await _tap(t, 'login-submit');
      return broker;
    }

    testWidgets('a locked PC opens the same page as a VM', (t) async {
      final broker = await signedIn(t);
      await t.tap(find.byKey(_main));
      await pumpWork(t);
      await t.tap(find.text('Console로 열기').last);
      await pumpWork(t);
      expect(opened, [
        {
          'origin': origin.origin,
          'desktopId': _id,
          'attachPath': '/console/$_id/attach',
          'code': 'c' * 43,
        },
      ]);
      expect(broker.connects, 0);
    });

    for (final (name, now) in [
      ('unlocked meanwhile', _pc(offer: null, reason: null)),
      ('signed out meanwhile', _pc(reason: 'windows_login_required')),
    ]) {
      testWidgets('a PC $name is refused by the fresh list', (t) async {
        final broker = await signedIn(t);
        await t.tap(find.byKey(_main));
        await pumpWork(t);
        broker.assigned = [now];
        await t.tap(find.text('Console로 열기').last);
        await pumpWork(t);
        expect(opened, isEmpty);
        expect(broker.webViewGrants, 0);
        expect(find.textContaining('지금은 Console을 열 수 없어요.'), findsOneWidget);
      });
    }
  });
}
