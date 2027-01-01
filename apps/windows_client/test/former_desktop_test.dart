// A machine that changes its kind (a local PC whose Proxmox was connected, or
// a VM whose Proxmox is gone) is listed under a new id, with the one it had as
// `formerId` (the broker's desktop-kind.mjs). What the app remembers, and what
// is open while it happens: no broker, Host or real window here. Where the
// window stands is in test/native/session_place_test.cpp, the phone's in
// test/android/android_former_desktop_test.dart.
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/app.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/client_tray.dart';
import 'package:multitap_client/data/desktop_mapping.dart';
import 'package:multitap_client/data/launcher_memory.dart';
import 'package:multitap_client/data/session_windows.dart';
import 'package:multitap_client/models/desktop_id.dart';
import 'package:multitap_client/models/desktop_machine.dart';
import 'package:multitap_client/models/session_display_mode.dart';
import 'package:multitap_client/models/stream_options.dart';
import 'package:multitap_client/ui/desktop_tile.dart';
import 'package:multitap_client/ui/remote_view.dart';

import 'auth_flow_test.dart' show TestBroker, TestLoginMemory, fixtureOrigin;
import 'helpers/stream_connect_consent.dart' show acceptStreamConnect;
import 'launcher_view_test.dart' show showLauncherView, viewOrigin;

const _pc = 'pc-00000000-0000-4000-8000-000000000001';
const _pc2 = 'pc-00000000-0000-4000-8000-000000000002';

/// As the broker names the VM of a machine whose number is taken already.
const _vm = 'pve-10000000101';

Map<String, dynamic> _json(String id, {Object? formerId, String? kind}) => {
  'id': id,
  'name': '개발',
  'kind': kind ?? (id.startsWith('pc-') ? 'pc' : 'vm'),
  'description': '',
  'os': 'Windows',
  'status': 'ready',
  'canConnect': true,
  'localPcApproved': id.startsWith('pc-'),
  'powerState': 'running',
  'powerStale': false,
  'powerCheckedAt': '2026-10-22T09:00:00Z',
  'host': {
    'connected': true,
    'capabilities': {
      'service': true,
      'interactiveSession': true,
      'virtualDisplay': true,
    },
  },
  'formerId': ?formerId,
};

/// The card of [id]: a local PC or a VM by its id, as the broker lists them.
DesktopMachine _machine(
  String id, {
  String? formerId,
  String name = '개발',
  String description = '',
  bool off = false,
}) => DesktopMachine(
  id: id,
  name: name,
  description: description,
  kind: id.startsWith('pc-') ? MachineKind.pc : MachineKind.vm,
  status: off ? MachineStatus.poweredOff : MachineStatus.ready,
  specification: 'Windows 11',
  accent: Colors.blue,
  formerId: formerId,
  localPcApproved: id.startsWith('pc-'),
  hostOnline: !off,
  interactiveSession: !off,
  virtualDisplayReady: !off,
  powerState: off ? 'stopped' : 'running',
  powerStale: false,
  organize: const DesktopOrganize(supported: true),
);

class _CountedMemory extends SessionLauncherMemory {
  int saves = 0;
  @override
  Future<void> save(String server, LauncherPreferences preferences) {
    saves++;
    return super.save(server, preferences);
  }
}

class _Tray implements ClientTray, TrayDesktops {
  List<TrayDesktop> shown = const [];
  void Function(String desktopId)? choose;
  @override
  void attachDesktops(void Function(String desktopId) onChosen) =>
      choose = onChosen;
  @override
  Future<void> showDesktops(List<TrayDesktop> desktops) async =>
      shown = desktops;
  @override
  void attach(Future<void> Function() onHidden) {}
  @override
  Future<bool> balloon(String text) async => false;
  @override
  Future<bool> hasRemoteSessions() async => false;
  @override
  void dispose() {}
}

/// The ids that power was asked for.
class _Broker extends TestBroker {
  final powers = <String>[];
  @override
  Future<BrokerPowerResult> requestPower(
    String token,
    String desktopId,
    String action,
  ) {
    powers.add('$desktopId $action');
    return super.requestPower(token, desktopId, action);
  }
}

const _fullscreen = SessionDisplayMode.fullscreen;
const _windowed = SessionDisplayMode.windowed;
final _question = find.byKey(const Key('connect-confirm-dialog'));
final _inFullScreen = find.text('스트리밍 · 전체 화면');
final _inWindow = find.text('스트리밍 연결');

/// Whether the keyboard is on the card of [id].
bool _focused(WidgetTester t, String id) => t
    .widgetList<DesktopTile>(find.byType(DesktopTile))
    .singleWhere((tile) => tile.machine.id == id)
    .focusNode!
    .hasFocus;

void main() {
  group('the id from before', () {
    test('is read from the list only when it is the id of another desktop', () {
      String? read(Object? former, [String id = _vm]) =>
          BrokerDesktop.fromJson(_json(id, formerId: former)).formerId;
      expect(read(_pc), _pc);
      expect(read('pve-101', _pc), 'pve-101');
      // A broker before 1.2.136, and a desktop that never changed.
      expect(read(null), isNull);
      for (final bad in <Object>[
        _vm,
        '',
        101,
        true,
        [_pc],
        {'id': _pc},
        'pve-',
        'pve-1234567890123',
        'pve-101 ',
        ' pve-101',
        'pve-101\n',
        'PVE-101',
        'pc-1',
        _pc.toUpperCase(),
        '$_pc|pve-101',
        'a' * 200,
      ]) {
        expect(read(bad), isNull, reason: '$bad');
      }
    });

    test('goes with the desktop through every later reading of its state', () {
      final machine = machineFromBroker(
        BrokerDesktop.fromJson(_json(_vm, formerId: _pc)),
      );
      expect((machine.id, machine.formerId), (_vm, _pc));
      for (final copy in [
        machine.withPower(
          state: 'running',
          checkedAt: null,
          stale: false,
          busy: false,
        ),
        machine.withDisplay(machine.display),
        machine.withResources(machine.resources),
        machine.withOrganize(const DesktopOrganize(favorite: true)),
        machine.withPcPower(const PcPowerState()),
        machine.withHostUpdate(const HostUpdateState()),
      ]) {
        expect((copy.id, copy.formerId), (_vm, _pc));
      }
      expect(
        machineFromBroker(BrokerDesktop.fromJson(_json(_vm))).formerId,
        isNull,
      );
    });

    test('names its desktop while no other has it; of two it names none', () {
      String? named(List<DesktopMachine> list, String id) => desktopNamed(
        list,
        has: (machine) => machine.id == id,
        had: (machine) => machine.formerId == id,
      )?.id;
      final changed = _machine(_vm, formerId: _pc);
      final other = _machine('pve-7');
      expect(named([other, changed], _vm), _vm);
      expect(named([other, changed], _pc), _vm);
      // A server restored from a backup lists the old one itself.
      expect(named([changed, _machine(_pc)], _pc), _pc);
      expect(named([changed, _machine('pve-9', formerId: _pc)], _pc), isNull);
      expect(named([other], _pc), isNull);
      expect(named(const [], _pc), isNull);
    });
  });

  group('the new ids', () {
    /// What the remote window of the released Windows app 1.1.117 opens: the
    /// rule of its SessionWindowLaunch.fromMap, kept here as it was.
    bool released(String id, {required bool approved}) =>
        RegExp(
          r'^(?:pve-[0-9]{1,12}|pc-[a-f0-9]{8}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{4}-[a-f0-9]{12})$',
        ).hasMatch(id) &&
        !(id.startsWith('pc-') && !approved);

    /// The same question to the app of today, over what its own launcher
    /// sends.
    bool today(DesktopMachine machine) {
      final sent = SessionWindowLaunch(
        origin: Uri.parse('https://fixture.invalid'),
        token: 'isolated-memory-only',
        expiresAt: DateTime.now().add(const Duration(minutes: 3)),
        desktopId: machine.id,
        name: machine.name,
        localPcApproved: machine.localPcApproved,
        mode: _windowed,
        options: const StreamOptions(),
      ).toMap();
      try {
        return SessionWindowLaunch.fromMap(sent).desktopId == machine.id;
      } on FormatException {
        return false;
      }
    }

    test('open in the released app and in this one', () {
      // pve-<number>, pve-<k * 10^10 + number> when it is taken (k to 99), and
      // a local PC.
      for (final id in [
        'pve-100',
        'pve-999999999',
        'pve-10000000100',
        'pve-990999999999',
        _pc,
      ]) {
        final machine = machineFromBroker(
          BrokerDesktop.fromJson(_json(id, formerId: 'pve-5')),
        );
        expect(released(id, approved: machine.localPcApproved), isTrue, reason: id);
        expect(today(machine), isTrue, reason: id);
      }
      // Why the id changes with the kind: the old one as a VM opens nowhere.
      final kept = machineFromBroker(
        BrokerDesktop.fromJson(_json(_pc, kind: 'vm')),
      );
      expect(kept.localPcApproved, isFalse);
      expect(released(_pc, approved: false), isFalse);
      expect(today(kept), isFalse);
    });

    test('a window of a changed desktop says so to the runner, others say '
        'nothing new', () async {
      final messenger =
          TestWidgetsFlutterBinding.ensureInitialized().defaultBinaryMessenger;
      final calls = <MethodCall>[];
      messenger.setMockMethodCallHandler(SessionWindows.channel, (call) async {
        calls.add(call);
        return call.method == 'open' ? {'opened': true} : true;
      });
      addTearDown(
        () => messenger.setMockMethodCallHandler(SessionWindows.channel, null),
      );
      final origin = Uri.parse('https://fixture.invalid');
      Future<void> both(String? formerId) async {
        await SessionWindows.prepare(
          origin: origin,
          desktopId: _vm,
          name: '개발',
          formerId: formerId,
        );
        await SessionWindows.open(
          SessionWindowLaunch(
            origin: origin,
            token: 'isolated-memory-only',
            expiresAt: DateTime.now().add(const Duration(minutes: 3)),
            desktopId: _vm,
            name: '개발',
            mode: _windowed,
            options: const StreamOptions(),
          ),
          formerId: formerId,
        );
      }

      await both(_pc);
      await both(null);
      expect([for (final call in calls) call.method], [
        'prepare',
        'open',
        'prepare',
        'open',
      ]);
      for (final call in calls.take(2)) {
        final sent = call.arguments as Map;
        expect(sent['key'], 'https://fixture.invalid|$_vm');
        expect(sent['formerKey'], 'https://fixture.invalid|$_pc');
        // The remote window itself is told of the desktop's own id only.
        expect('${sent['payload']}', isNot(contains(_pc)));
      }
      for (final call in calls.skip(2)) {
        expect((call.arguments as Map).containsKey('formerKey'), isFalse);
      }
    });
  });

  group('two VMs with the same number, on two Proxmox servers', () {
    final first = _machine('pve-100', description: 'Proxmox VM 100');
    final second = _machine(
      'pve-10000000100',
      name: '디자인',
      description: 'Proxmox VM 100',
    );

    testWidgets('are two cards, each with its own state and its own window', (
      t,
    ) async {
      final memory = SessionLauncherMemory();
      await memory.save(
        viewOrigin,
        const LauncherPreferences(modes: {'pve-10000000100': _fullscreen}),
      );
      final f = await showLauncherView(
        t,
        memory: memory,
        machines: [first, second],
      );
      expect(find.byType(DesktopTile), findsNWidgets(2));
      expect(_inFullScreen, findsOneWidget);
      await t.tap(find.byKey(const Key('open-pve-100')));
      await acceptStreamConnect(t, 'pve-100');
      await t.pumpAndSettle();
      await t.tap(find.byKey(const Key('open-pve-10000000100')));
      await acceptStreamConnect(t, 'pve-10000000100');
      await t.pumpAndSettle();
      expect(f.opens, [
        ('pve-100', _windowed),
        ('pve-10000000100', _fullscreen),
      ]);
      // Searched by that number, both are found: neither is hidden.
      await t.sendKeyDownEvent(LogicalKeyboardKey.controlLeft);
      await t.sendKeyEvent(LogicalKeyboardKey.keyF);
      await t.sendKeyUpEvent(LogicalKeyboardKey.controlLeft);
      await t.pumpAndSettle();
      await t.enterText(find.byKey(const Key('desktop-search-input')), '100');
      await t.pumpAndSettle();
      expect(find.byType(DesktopTile), findsNWidgets(2));
      expect(t.takeException(), isNull);
    });
  });

  group('the launcher', () {
    testWidgets('opens a changed desktop in full screen as it was left, and '
        'remembers that for it alone from then on', (t) async {
      final memory = _CountedMemory();
      await memory.save(
        viewOrigin,
        const LauncherPreferences(
          lastDesktop: _pc,
          modes: {_pc: _fullscreen},
        ),
      );
      memory.saves = 0;
      final f = await showLauncherView(
        t,
        memory: memory,
        machines: [_machine('pve-7', name: '다른 것'), _machine(_pc)],
      );
      expect(_inFullScreen, findsOneWidget);
      expect(memory.saves, 0);
      // The next read of the list: the same machine, now a VM.
      f.machines.value = [
        _machine('pve-7', name: '다른 것'),
        _machine(_vm, formerId: _pc),
      ];
      await t.pumpAndSettle();
      expect(find.byType(DesktopTile), findsNWidgets(2));
      expect(find.byKey(const Key('card-$_pc')), findsNothing);
      expect(_inFullScreen, findsOneWidget);
      expect(memory.saves, 1);
      // Copied, not moved: a restored server lists the old one again.
      var kept = await memory.load(viewOrigin);
      expect(kept.modes, {_pc: _fullscreen, _vm: _fullscreen});
      await t.tap(find.byKey(const Key('open-$_vm')));
      await acceptStreamConnect(t, _vm);
      await t.pumpAndSettle();
      expect(f.opens, [(_vm, _fullscreen)]);

      // Its user opens it in a window: that is its own, whatever the old says.
      await t.tap(find.byKey(const Key('stream-modes-$_vm')));
      await t.pumpAndSettle();
      await t.tap(find.byKey(const Key('stream-mode-windowed')));
      await acceptStreamConnect(t, _vm);
      await t.pumpAndSettle();
      expect(_inFullScreen, findsNothing);
      final saves = memory.saves;
      for (var i = 0; i < 2; i++) {
        f.machines.value = [_machine(_vm, formerId: _pc)];
        await t.pumpAndSettle();
      }
      expect(_inWindow, findsOneWidget);
      expect(memory.saves, saves, reason: 'nothing new is written');
      // Nor with the next start of the app.
      await t.pumpWidget(const SizedBox());
      await showLauncherView(
        t,
        memory: memory,
        machines: [_machine(_vm, formerId: _pc)],
      );
      expect(_inWindow, findsOneWidget);
      kept = await memory.load(viewOrigin);
      expect(kept.modes, {_pc: _fullscreen});
      expect(t.takeException(), isNull);
    });

    testWidgets('starts on the desktop used last when that has a new id now', (
      t,
    ) async {
      final memory = SessionLauncherMemory();
      await memory.save(
        viewOrigin,
        const LauncherPreferences(
          lastDesktop: 'pve-101',
          modes: {'pve-101': _fullscreen},
        ),
      );
      // The other way round: a VM that goes on as a local PC.
      await showLauncherView(
        t,
        memory: memory,
        machines: [
          _machine('pve-7', name: '다른 것'),
          _machine(_pc, formerId: 'pve-101'),
        ],
      );
      expect(_focused(t, _pc), isTrue);
      expect(_focused(t, 'pve-7'), isFalse);
      expect(_inFullScreen, findsOneWidget);
      // A VM with that id again is another desktop, and is meant itself.
      await t.pumpWidget(const SizedBox());
      await showLauncherView(
        t,
        memory: memory,
        machines: [_machine(_pc, formerId: 'pve-101'), _machine('pve-101')],
      );
      expect(_focused(t, 'pve-101'), isTrue);
    });

    testWidgets('leaves alone what two desktops claim, and takes nothing from '
        'a desktop that was left in a window', (t) async {
      final memory = _CountedMemory();
      await memory.save(
        viewOrigin,
        const LauncherPreferences(
          lastDesktop: _pc,
          modes: {'pve-3': _fullscreen},
        ),
      );
      memory.saves = 0;
      await showLauncherView(
        t,
        memory: memory,
        machines: [
          _machine('pve-7', name: '첫째'),
          _machine('pve-8', formerId: _pc),
          _machine('pve-9', formerId: _pc),
        ],
      );
      expect(_focused(t, 'pve-7'), isTrue, reason: 'which one is not known');
      expect(_inFullScreen, findsNothing);
      expect(memory.saves, 0);
    });

    testWidgets('details that are open go on with the desktop', (t) async {
      final f = await showLauncherView(t, machines: [_machine(_pc)]);
      await t.tap(find.byKey(const Key('desktop-more-$_pc')));
      await t.pumpAndSettle();
      await t.tap(find.byKey(const Key('details-$_pc')));
      await t.pumpAndSettle();
      expect(find.byKey(const Key('readiness-dialog')), findsOneWidget);
      f.machines.value = [_machine(_vm, formerId: _pc, name: '새 이름')];
      await t.pumpAndSettle();
      expect(
        find.descendant(
          of: find.byKey(const Key('readiness-dialog')),
          matching: find.textContaining('새 이름'),
        ),
        findsWidgets,
      );
      expect(t.takeException(), isNull);
    });

    testWidgets('a menu that is open over the card that goes breaks nothing', (
      t,
    ) async {
      final f = await showLauncherView(t, machines: [_machine(_pc)]);
      await t.tap(find.byKey(const Key('desktop-more-$_pc')));
      await t.pumpAndSettle();
      expect(find.byKey(const Key('details-$_pc')), findsOneWidget);
      f.machines.value = [_machine(_vm, formerId: _pc)];
      await t.pumpAndSettle();
      expect(find.byKey(const Key('card-$_vm')), findsOneWidget);
      expect(find.byKey(const Key('card-$_pc')), findsNothing);
      expect(f.opens, isEmpty);
      expect(f.powers, isEmpty);
      expect(t.takeException(), isNull);
    });

    testWidgets('a wait to connect ends with the id it was for', (t) async {
      final f = await showLauncherView(
        t,
        machines: [_machine('pve-101', off: true)],
      );
      await t.tap(find.byKey(const Key('start-pve-101')));
      await t.pumpAndSettle();
      await t.tap(find.byKey(const Key('confirm-power-connect-pve-101')));
      await t.pump(const Duration(milliseconds: 400));
      expect(find.byKey(const Key('cancel-start-pve-101')), findsOneWidget);
      f.machines.value = [_machine(_pc, formerId: 'pve-101')];
      await t.pumpAndSettle();
      expect(find.byKey(const Key('cancel-start-pve-101')), findsNothing);
      expect(find.byKey(const Key('cancel-start-$_pc')), findsNothing);
      await t.pump(const Duration(minutes: 1));
      expect(f.opens, isEmpty, reason: 'nobody was asked about the new one');
      expect(f.powers, [('pve-101', 'start')]);
      expect(t.takeException(), isNull);
    });

    testWidgets('the filter for local PCs goes back to all when the last one '
        'became a VM', (t) async {
      final f = await showLauncherView(
        t,
        machines: [_machine('pve-7', name: '다른 것'), _machine(_pc)],
      );
      await t.tap(find.byKey(const Key('kind-pc')));
      await t.pumpAndSettle();
      expect(find.byKey(const Key('card-$_pc')), findsOneWidget);
      expect(find.byKey(const Key('card-pve-7')), findsNothing);
      f.machines.value = [
        _machine('pve-7', name: '다른 것'),
        _machine(_vm, formerId: _pc),
      ];
      await t.pumpAndSettle();
      expect(find.byKey(const Key('desktop-kind')), findsNothing);
      expect(find.byKey(const Key('card-$_vm')), findsOneWidget);
      expect(find.byKey(const Key('card-pve-7')), findsOneWidget);
      expect(t.takeException(), isNull);
    });
  });

  group('the whole app', () {
    setUp(() {
      final messenger =
          TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
      for (final name in [
        'multitap/window',
        'multitap/window/events',
        'multitap/window/close',
      ]) {
        final channel = MethodChannel(name);
        messenger.setMockMethodCallHandler(
          channel,
          (call) async => name == 'multitap/window/close' ? true : null,
        );
        addTearDown(() => messenger.setMockMethodCallHandler(channel, null));
      }
    });

    BrokerDesktop listed(String id, {String? formerId, String name = '개발'}) =>
        BrokerDesktop(
          id: id,
          name: name,
          kind: id.startsWith('pc-') ? 'pc' : 'vm',
          description: '',
          os: 'Windows 11',
          status: 'ready',
          canConnect: true,
          canStream: true,
          hostConnected: true,
          interactiveSession: true,
          virtualDisplayReady: true,
          localPcApproved: id.startsWith('pc-'),
          formerId: formerId,
          monitors: const [
            RemoteMonitor(id: '0', width: 1920, height: 1080, primary: true),
          ],
          power: const BrokerPowerSnapshot(state: 'running', stale: false),
        );

    Future<(_Broker, _Tray)> started(
      WidgetTester t,
      List<BrokerDesktop> list,
    ) async {
      final api = _Broker()..assigned = list;
      final tray = _Tray();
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
      await t.enterText(find.byKey(const Key('sign-in-id')), 'alice');
      await t.enterText(
        find.byKey(const Key('sign-in-password')),
        'secret-pass',
      );
      await t.tap(find.byKey(const Key('login-submit')));
      await t.pumpAndSettle();
      expect(find.byKey(const Key('workspace-account')), findsOneWidget);
      return (api, tray);
    }

    testWidgets('a choice in the tray menu from before the change asks about '
        'the desktop it became', (t) async {
      final (api, tray) = await started(t, [listed(_pc), listed('pve-7')]);
      expect([for (final row in tray.shown) row.id], [_pc, 'pve-7']);
      api.assigned = [
        listed('pve-7', name: '다른 것'),
        listed(_vm, formerId: _pc),
      ];
      tray.choose!(_pc);
      await t.pumpAndSettle();
      expect(_question, findsOneWidget);
      expect(find.byKey(const Key('confirm-connect-$_vm')), findsOneWidget);
      expect([for (final row in tray.shown) row.id], ['pve-7', _vm]);
      // Chosen once more, by the old id or the new: its question is there.
      for (final id in [_pc, _vm]) {
        tray.choose!(id);
        await t.pumpAndSettle();
        expect(_question, findsOneWidget);
        expect(find.byType(SnackBar), findsNothing);
      }
      expect(api.connects, 0);
      await t.tap(find.byKey(const Key('cancel-connect-$_vm')));
      await t.pumpAndSettle();
      // One that nobody has or had is said, as before.
      tray.choose!(_pc2);
      await t.pumpAndSettle();
      expect(_question, findsNothing);
      expect(
        find.text('연결 준비 상태가 바뀌었어요. 목록을 다시 확인하세요.'),
        findsOneWidget,
      );
    });

    /// The list is read while a question is open: the tray menu's choice does.
    Future<void> readAgain(WidgetTester t, _Tray tray, String id) async {
      tray.choose!(id);
      await t.pumpAndSettle();
      ScaffoldMessenger.of(
        t.element(find.byKey(const Key('workspace-account'))),
      ).clearSnackBars();
      await t.pumpAndSettle();
    }

    testWidgets('a yes to a connect question about the old id opens nothing, '
        'and the new card asks its own', (t) async {
      final (api, tray) = await started(t, [listed(_pc), listed('pve-7')]);
      await t.tap(find.byKey(const Key('open-$_pc')));
      await t.pumpAndSettle();
      expect(_question, findsOneWidget);
      api.assigned = [listed(_vm, formerId: _pc), listed('pve-7')];
      await readAgain(t, tray, 'pve-7');
      expect(find.byKey(const Key('card-$_vm')), findsOneWidget);
      await acceptStreamConnect(t, _pc);
      await t.pumpAndSettle();
      expect(api.connects, 0);
      expect(find.byType(RemoteView), findsNothing);
      expect(
        find.text('연결 준비 상태가 바뀌었어요. 목록을 다시 확인하세요.'),
        findsOneWidget,
      );
      await t.tap(find.byKey(const Key('open-$_vm')));
      await acceptStreamConnect(t, _vm);
      expect(t.widget<RemoteView>(find.byType(RemoteView)).machine.id, _vm);
      await t.pumpWidget(const SizedBox.shrink());
      await t.pump(const Duration(seconds: 10));
    });

    testWidgets('a yes to a power question about the old id sends nothing', (
      t,
    ) async {
      final (api, tray) = await started(t, [listed('pve-101')]);
      await t.tap(find.byKey(const Key('desktop-more-pve-101')));
      await t.pumpAndSettle();
      await t.tap(find.byKey(const Key('desktop-power-pve-101')));
      await t.pumpAndSettle();
      await t.tap(find.byKey(const Key('power-reboot-pve-101')));
      await t.pumpAndSettle();
      final yes = find.byKey(const Key('confirm-power-reboot-pve-101'));
      expect(yes, findsOneWidget);
      api.assigned = [listed(_pc, formerId: 'pve-101')];
      await readAgain(t, tray, 'pve-101');
      expect(find.byKey(const Key('card-$_pc')), findsOneWidget);
      expect(yes, findsOneWidget);
      await t.tap(yes);
      await t.pumpAndSettle();
      expect(api.powers, isEmpty);
      expect(
        find.textContaining('이 데스크톱을 쓸 권한이 없거나 배정이 바뀌었어요'),
        findsOneWidget,
      );
      expect(t.takeException(), isNull);
    });
  });
}
