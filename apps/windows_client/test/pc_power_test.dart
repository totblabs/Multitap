import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';

import 'package:multitap_client/app.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/desktop_mapping.dart';
import 'package:multitap_client/models/desktop_machine.dart';
import 'package:multitap_client/ui/desktop_readiness.dart';
import 'package:multitap_client/ui/workspace_shell.dart';

import 'auth_flow_test.dart' show TestBroker;
import 'helpers/hanging_pc.dart';
import 'helpers/pump_work.dart';

// Local PC power (pc-power-v1) in the Windows client: parsing, the offered
// actions and the ⏻ flows against a recording broker. Nothing here reaches a
// PC; the broker's answers are fixtures.
const pcId = 'pc-a1234567-89ab-cdef-8123-0123456789ab';
const taskId = '6f1b4f7e-2c9d-4b8a-9e3f-0123456789ab';

Map<String, dynamic> pcJson({
  bool online = true,
  Object? pcPower = const {
    'protocol': 'pc-power-v1',
    'actions': ['shutdown', 'reboot'],
    'wake': true,
    'busy': false,
  },
}) => {
  'id': pcId,
  'name': 'TOWER-PC',
  'kind': 'pc',
  'description': '',
  'os': 'Windows',
  'status': online ? 'ready' : 'host_offline',
  'canConnect': online,
  'localPcApproved': true,
  'host': online ? {'connected': true} : {'connected': false},
  'pcPower': ?pcPower,
};

BrokerDesktop pc({
  String id = pcId,
  String name = 'TOWER-PC',
  bool online = true,
  Set<String> actions = const {'shutdown', 'reboot'},
  bool wake = true,
  bool supported = true,
  String? wakeSender,
  String? wakeNetwork,
}) => BrokerDesktop(
  id: id,
  name: name,
  kind: 'pc',
  description: '',
  os: 'Windows',
  status: online ? 'ready' : 'host_offline',
  canConnect: false,
  localPcApproved: true,
  hostConnected: online,
  pcPower: supported
      ? PcPowerState(
          supported: true,
          actions: actions,
          wake: wake,
          wakeSender: wakeSender,
          wakeNetwork: wakeNetwork,
        )
      : PcPowerState.absent,
);

class PcBroker extends TestBroker implements PowerDiagnosticsBrokerApi {
  final requested = <String>[];

  /// Power actions the client refused without asking: (desktop, action, code).
  final refused = <(String, String, String)>[];
  @override
  void recordPowerRefused(
    String token,
    String desktopId,
    String action,
    String code,
  ) => refused.add((desktopId, action, code));

  String finalExit = 'OK';
  String finalStatus = 'stopped';
  @override
  Future<BrokerPowerResult> requestPower(
    String token,
    String id,
    String action,
  ) async {
    requested.add(action);
    return BrokerPowerResult(
      power: const BrokerPowerSnapshot(state: 'running', stale: false),
      task: BrokerPowerTask(
        id: taskId,
        desktopId: id,
        action: action,
        status: 'submitted',
      ),
    );
  }

  @override
  Future<BrokerPowerResult> power(
    String token,
    String id, {
    String? taskId,
  }) async => BrokerPowerResult(
    power: const BrokerPowerSnapshot(state: 'running', stale: false),
    task: BrokerPowerTask(
      id: taskId!,
      desktopId: id,
      action: requested.last,
      status: finalStatus,
      exitStatus: finalStatus == 'stopped' ? finalExit : null,
    ),
  );
}

class HangingPcBroker extends TestBroker with HangingPc {}

/// A PC whose Windows refuses because it is locked, on a server that offers
/// the same action by force (pc-power-force-v1).
class LockedPcBroker extends PcBroker implements ForcedPowerApi {
  final forced = <String>[];
  String forcedExit = 'OK';
  bool canForce = true, listFails = false;
  @override
  Future<List<BrokerDesktop>> desktops(String token) => listFails
      ? Future.error(const BrokerException('network_error'))
      : super.desktops(token);
  @override
  Future<BrokerPowerResult> requestForcedPower(
    String token,
    String id,
    String action,
  ) {
    forced.add(action);
    finalExit = forcedExit;
    return requestPower(token, id, action);
  }

  @override
  Future<BrokerPowerResult> power(
    String token,
    String id, {
    String? taskId,
  }) async {
    final told = await super.power(token, id, taskId: taskId);
    return BrokerPowerResult(
      power: told.power,
      task: BrokerPowerTask(
        id: told.task!.id,
        desktopId: id,
        action: told.task!.action,
        status: told.task!.status,
        exitStatus: told.task!.exitStatus,
        canForce: canForce && told.task!.exitStatus == 'machine_locked',
      ),
    );
  }
}

void main() {
  test('pcPower parses leniently; a VM never carries it', () {
    final online = BrokerDesktop.fromJson(pcJson());
    expect(online.pcPower.supported, isTrue);
    expect(online.pcPower.actions, {'shutdown', 'reboot'});
    expect(online.pcPower.wake, isTrue);
    expect(
      BrokerDesktop.fromJson(
        pcJson(
          pcPower: {
            'protocol': 'pc-power-v1',
            'actions': ['start', 'stop', 'format', 7],
            'wake': false,
          },
        ),
      ).pcPower.actions,
      {'start'},
      reason: 'Only start, shutdown and reboot are ever offered.',
    );
    for (final bad in <Object?>[
      null,
      'yes',
      {'protocol': 'pc-power-v2', 'actions': <String>[], 'wake': true},
      {'protocol': 'pc-power-v1', 'actions': 'shutdown', 'wake': true},
      {
        'protocol': 'pc-power-v1',
        'actions': <String>[],
        'wake': 'true',
      },
    ]) {
      expect(
        BrokerDesktop.fromJson(pcJson(pcPower: bad)).pcPower.supported,
        isFalse,
      );
    }
    final busy = BrokerDesktop.fromJson(
      pcJson(
        pcPower: {
          'protocol': 'pc-power-v1',
          'actions': <String>[],
          'wake': true,
          'busy': true,
          'task': {
            'id': taskId,
            'desktopId': pcId,
            'action': 'reboot',
            'status': 'submitted',
            'exitStatus': null,
            'submittedAt': '2026-11-02T00:00:00.000Z',
            'checkedAt': null,
          },
        },
      ),
    );
    expect(busy.powerBusy, isTrue);
    expect(busy.powerTask?.action, 'reboot');
    final vm = BrokerDesktop.fromJson({
      ...pcJson(),
      'id': 'pve-170',
      'kind': 'vm',
    });
    expect(vm.pcPower.supported, isFalse);
  });

  test('A PC offers 종료/다시 시작 online, 켜기 offline with a wake address, never 정지', () {
    final online = machineFromBroker(pc());
    expect(
      [online.canShutdown, online.canReboot, online.canStart, online.canStop],
      [true, true, false, false],
    );
    expect(online.pcPowerRefusal('start'), 'invalid_power_state');
    expect(online.pcPowerRefusal('stop'), 'invalid_power_action');
    expect(online.pcPowerRefusal('reboot'), isNull);
    expect(online.pcPowerRefusal('reboot', pending: true), 'power_in_progress');
    final old = machineFromBroker(pc(actions: const {}));
    expect([old.canShutdown, old.canReboot], [false, false]);
    expect(old.pcPowerRefusal('reboot'), 'invalid_power_state');
    final offline = machineFromBroker(
      pc(online: false, actions: const {'start'}),
    );
    expect([offline.canStart, offline.canShutdown], [true, false]);
    final unreachable = machineFromBroker(
      pc(online: false, actions: const {}, wake: false),
    );
    expect(unreachable.pcPowerRefusal('start'), 'pc_wake_unavailable');
    final released = machineFromBroker(pc(supported: false));
    expect(released.pcPowerRefusal('reboot'), 'invalid_power_action');
  });

  test('Only a 종료 or 다시 시작 that Windows took leaves the way free for another', () {
    DesktopMachine at(String? action, String status, {bool online = true}) =>
        machineFromBroker(
          BrokerDesktop.fromJson(
            pcJson(
              online: online,
              pcPower: {
                'protocol': 'pc-power-v1',
                'actions': online ? ['shutdown', 'reboot'] : ['start'],
                'wake': true,
                'busy': true,
                if (action != null)
                  'task': {
                    'id': taskId,
                    'desktopId': pcId,
                    'action': action,
                    'status': status,
                    'exitStatus': null,
                    'submittedAt': '2026-12-27T00:00:00.000Z',
                    'checkedAt': null,
                  },
              },
            ),
          ),
        );
    List<bool> offers(DesktopMachine m) => [
      m.canStart,
      m.canShutdown,
      m.canReboot,
    ];
    final hangs = at('reboot', 'running');
    expect(offers(hangs), [false, true, true]);
    expect(hangs.pcPowerRefusal('shutdown', pending: true), isNull);
    // It is under way all the same: no connection, and the card says which.
    final card = DesktopReadiness.of(hangs);
    expect([card.phase, card.canStream], [TilePhase.power, false]);
    expect(card.headline, '데스크톱을 다시 시작하는 중이에요');
    // It went off without a word: 켜기 is what it offers.
    expect(offers(at('shutdown', 'running', online: false)), [
      true,
      false,
      false,
    ]);
    for (final (why, waits, action) in [
      ('Windows has not answered', at('reboot', 'submitted'), 'shutdown'),
      ('the PC starts', at('start', 'running', online: false), 'start'),
      // Only that something runs is told of another account's request.
      ('another account asked', at(null, ''), 'shutdown'),
    ]) {
      expect(offers(waits), [false, false, false], reason: why);
      expect(waits.pcPowerRefusal(action), 'power_in_progress', reason: why);
    }
  });

  Future<void> login(WidgetTester tester, TestBroker api) async {
    tester.view.physicalSize = const Size(1440, 900);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.resetPhysicalSize);
    addTearDown(tester.view.resetDevicePixelRatio);
    await tester.pumpWidget(
      MultitapApp(api: api, serverOrigin: Uri.parse('https://cloud.example.com')),
    );
    await pumpWork(tester);
    await tester.enterText(find.byKey(const Key('sign-in-id')), 'qa-user');
    await tester.enterText(
      find.byKey(const Key('sign-in-password')),
      'qa-password',
    );
    await tester.tap(find.byKey(const Key('login-submit')));
    await pumpWork(tester);
  }

  testWidgets(
    'An online PC restarts from ⏻ after the same unsaved-work question; there is no 정지',
    (tester) async {
      final api = PcBroker()..assigned = [pc()];
      await login(tester, api);
      await tester.tap(find.byKey(const Key('desktop-power-$pcId')));
      await pumpWork(tester);
      expect(find.byKey(const Key('power-stop-$pcId')), findsNothing);
      expect(find.byKey(const Key('power-start-$pcId')), findsNothing);
      expect(find.byKey(const Key('power-shutdown-$pcId')), findsOneWidget);
      await tester.tap(find.byKey(const Key('power-reboot-$pcId')));
      await pumpWork(tester);
      expect(find.text('로컬 PC를 다시 시작할까요?'), findsOneWidget);
      expect(find.text('저장하지 않은 작업이 있으면 먼저 저장하세요.'), findsOneWidget);
      expect(api.requested, isEmpty, reason: 'It asks first.');
      await tester.tap(find.byKey(const Key('confirm-power-reboot-$pcId')));
      await tester.pump();
      expect(api.requested, ['reboot']);
      await tester.pump(const Duration(seconds: 1));
      await pumpWork(tester);
      expect(find.textContaining('Windows가 다시 시작 요청을 받았어요'), findsOneWidget);
    },
  );

  test('canForce is read only when the server says so', () {
    Map<String, dynamic> task([Object? canForce]) => {
      'id': taskId,
      'desktopId': pcId,
      'action': 'reboot',
      'status': 'stopped',
      'exitStatus': 'machine_locked',
      'canForce': ?canForce,
    };
    expect(BrokerPowerTask.fromJson(task(true)).canForce, isTrue);
    expect(BrokerPowerTask.fromJson(task()).canForce, isFalse);
    expect(BrokerPowerTask.fromJson(task('yes')).canForce, isFalse);
  });

  for (final agrees in [true, false]) {
    testWidgets(
      'A locked PC asks once more before it is restarted by force: ${agrees ? 'agreed' : 'canceled'}',
      (tester) async {
        final api = LockedPcBroker()
          ..assigned = [pc()]
          ..finalExit = 'machine_locked';
        await login(tester, api);
        await tester.tap(find.byKey(const Key('desktop-power-$pcId')));
        await pumpWork(tester);
        await tester.tap(find.byKey(const Key('power-reboot-$pcId')));
        await pumpWork(tester);
        await tester.tap(find.byKey(const Key('confirm-power-reboot-$pcId')));
        await tester.pump();
        await tester.pump(const Duration(seconds: 1));
        await pumpWork(tester);
        expect(find.text('강제로 다시 시작할까요?'), findsOneWidget);
        expect(find.textContaining('저장하지 않은 작업은 사라져요'), findsOneWidget);
        expect(api.forced, isEmpty, reason: 'nothing before the answer');
        final answer = agrees ? 'confirm' : 'cancel';
        await tester.tap(find.byKey(Key('$answer-force-reboot-$pcId')));
        await tester.pump();
        await tester.pump(const Duration(seconds: 1));
        await pumpWork(tester);
        expect(api.forced, agrees ? ['reboot'] : isEmpty);
        expect(
          find.textContaining('Windows가 다시 시작 요청을 받았어요'),
          agrees ? findsOneWidget : findsNothing,
        );
        expect(find.textContaining('잠겨'), findsNothing);
      },
    );
  }

  for (final (sender, warns) in [
    ('none', true),
    ('host', false),
    ('server', false),
    (null, false),
  ]) {
    testWidgets(
      '종료 of a PC that nobody could start again says so first: $sender',
      (tester) async {
        final api = PcBroker()
          ..assigned = [pc(wakeSender: sender, wakeNetwork: 'known')];
        await login(tester, api);
        await tester.tap(find.byKey(const Key('desktop-power-$pcId')));
        await pumpWork(tester);
        // A restart brings it back by itself: no such word there.
        await tester.tap(find.byKey(const Key('power-reboot-$pcId')));
        await pumpWork(tester);
        expect(find.textContaining('다시 켤 수 없어요'), findsNothing);
        await tester.tap(find.byKey(const Key('cancel-power-reboot-$pcId')));
        await pumpWork(tester);
        await tester.tap(find.byKey(const Key('desktop-power-$pcId')));
        await pumpWork(tester);
        await tester.tap(find.byKey(const Key('power-shutdown-$pcId')));
        await pumpWork(tester);
        expect(
          find.textContaining('지금 끄면 앱에서는 다시 켤 수 없어요.'),
          warns ? findsOneWidget : findsNothing,
        );
        expect(find.textContaining('먼저 저장하세요'), findsOneWidget);
        expect(api.requested, isEmpty);
        await tester.tap(find.byKey(const Key('confirm-power-shutdown-$pcId')));
        await tester.pump();
        await tester.pump(const Duration(seconds: 1));
        await pumpWork(tester);
        expect(api.requested, ['shutdown'], reason: 'the person decides');
      },
    );
  }

  testWidgets('A PC without a wake address says it too', (tester) async {
    final api = PcBroker()..assigned = [pc(wake: false)];
    await login(tester, api);
    await tester.tap(find.byKey(const Key('desktop-power-$pcId')));
    await pumpWork(tester);
    await tester.tap(find.byKey(const Key('power-shutdown-$pcId')));
    await pumpWork(tester);
    expect(find.textContaining('지금 끄면 앱에서는 다시 켤 수 없어요.'), findsOneWidget);
  });

  testWidgets('The second question of a locked PC goes by the list as it is by then', (
    tester,
  ) async {
    final api = LockedPcBroker()
      ..assigned = [pc(wakeSender: 'host')]
      ..finalExit = 'machine_locked';
    await login(tester, api);
    await tester.tap(find.byKey(const Key('desktop-power-$pcId')));
    await pumpWork(tester);
    await tester.tap(find.byKey(const Key('power-shutdown-$pcId')));
    await pumpWork(tester);
    expect(find.textContaining('다시 켤 수 없어요'), findsNothing);
    // The only other PC of its network is shut down meanwhile.
    api.assigned = [pc(wakeSender: 'none', wakeNetwork: 'known')];
    await tester.tap(find.byKey(const Key('confirm-power-shutdown-$pcId')));
    await tester.pump();
    await tester.pump(const Duration(seconds: 1));
    await pumpWork(tester);
    expect(find.text('강제로 종료할까요?'), findsOneWidget);
    expect(find.textContaining('지금 끄면 앱에서는 다시 켤 수 없어요.'), findsOneWidget);
    expect(api.forced, isEmpty);
  });

  // 01-01: two PCs that could only wake each other were shut down two seconds
  // apart. The list stands still while the first request runs.
  for (final answers in [true, false]) {
    testWidgets(
      '종료 of the second PC while the first is still going off: ${answers ? 'says so' : 'the list cannot be read'}',
      (tester) async {
        const otherId = 'pc-b1234567-89ab-cdef-8123-0123456789ab';
        final api = LockedPcBroker()
          ..assigned = [
            pc(wakeSender: 'host'),
            pc(id: otherId, name: 'OTHER-PC', wakeSender: 'host'),
          ]
          ..finalStatus = 'running';
        await login(tester, api);
        await tester.tap(find.byKey(const Key('desktop-power-$otherId')));
        await pumpWork(tester);
        await tester.tap(find.byKey(const Key('power-shutdown-$otherId')));
        await pumpWork(tester);
        expect(find.textContaining('다시 켤 수 없어요'), findsNothing);
        await tester.tap(
          find.byKey(const Key('confirm-power-shutdown-$otherId')),
        );
        await tester.pump();
        await tester.pump(const Duration(milliseconds: 300));
        expect(api.requested, ['shutdown']);
        // The server does not count on a PC that is going off.
        api
          ..assigned = [
            pc(wakeSender: 'none', wakeNetwork: 'known'),
            pc(id: otherId, name: 'OTHER-PC', wakeSender: 'host'),
          ]
          ..listFails = !answers;
        await tester.tap(find.byKey(const Key('desktop-power-$pcId')));
        await pumpWork(tester);
        await tester.tap(find.byKey(const Key('power-shutdown-$pcId')));
        await pumpWork(tester);
        expect(find.textContaining('먼저 저장하세요'), findsOneWidget);
        expect(
          find.textContaining('지금 끄면 앱에서는 다시 켤 수 없어요.'),
          answers ? findsOneWidget : findsNothing,
        );
        await tester.tap(find.byKey(const Key('cancel-power-shutdown-$pcId')));
        await pumpWork(tester);
        api
          ..listFails = false
          ..finalStatus = 'stopped';
        await tester.pump(const Duration(seconds: 1));
        await pumpWork(tester);
        expect(api.requested, ['shutdown']);
      },
    );
  }

  testWidgets('A list that could not be read after the refusal does not keep the agreed request back', (
    tester,
  ) async {
    final api = LockedPcBroker()
      ..assigned = [pc()]
      ..finalExit = 'machine_locked';
    await login(tester, api);
    await tester.tap(find.byKey(const Key('desktop-power-$pcId')));
    await pumpWork(tester);
    await tester.tap(find.byKey(const Key('power-reboot-$pcId')));
    await pumpWork(tester);
    await tester.tap(find.byKey(const Key('confirm-power-reboot-$pcId')));
    await tester.pump();
    api.listFails = true;
    await tester.pump(const Duration(seconds: 1));
    await pumpWork(tester);
    await tester.tap(find.byKey(const Key('confirm-force-reboot-$pcId')));
    await tester.pump();
    expect(api.forced, ['reboot']);
    api.listFails = false;
    await tester.pump(const Duration(seconds: 1));
    await pumpWork(tester);
    expect(find.textContaining('Windows가 다시 시작 요청을 받았어요'), findsOneWidget);
  });

  testWidgets('Where force is not offered, or refused too, the reason is told', (
    tester,
  ) async {
    final api = LockedPcBroker()
      ..assigned = [pc()]
      ..canForce = false
      ..finalExit = 'machine_locked';
    await login(tester, api);
    Future<void> restart() async {
      await tester.tap(find.byKey(const Key('desktop-power-$pcId')));
      await pumpWork(tester);
      await tester.tap(find.byKey(const Key('power-reboot-$pcId')));
      await pumpWork(tester);
      await tester.tap(find.byKey(const Key('confirm-power-reboot-$pcId')));
      await tester.pump();
      await tester.pump(const Duration(seconds: 1));
      await pumpWork(tester);
    }

    await restart();
    expect(find.byKey(const Key('confirm-force-reboot-$pcId')), findsNothing);
    expect(find.textContaining('잠겨 있어 Windows가'), findsOneWidget);
    expect(api.forced, isEmpty);
    ScaffoldMessenger.of(
      tester.element(find.byType(WorkspaceShell)),
    ).clearSnackBars();
    await tester.pump(const Duration(seconds: 1));
    api
      ..canForce = true
      ..forcedExit = 'other_users_signed_in';
    await restart();
    await tester.tap(find.byKey(const Key('confirm-force-reboot-$pcId')));
    await tester.pump();
    await tester.pump(const Duration(seconds: 1));
    await pumpWork(tester);
    expect(api.forced, ['reboot']);
    expect(find.textContaining('다른'), findsWidgets);
    expect(find.byKey(const Key('confirm-force-reboot-$pcId')), findsNothing);
  });

  testWidgets('A Windows refusal keeps its fixed reason', (tester) async {
    final api = PcBroker()
      ..assigned = [pc()]
      ..finalExit = 'machine_locked';
    await login(tester, api);
    final workspace = tester.widget<WorkspaceShell>(find.byType(WorkspaceShell));
    final failed = expectLater(
      workspace.onPower!(pcId, 'shutdown'),
      throwsA(
        isA<BrokerException>()
            .having((e) => e.code, 'code', 'machine_locked')
            .having((e) => e.message, 'message', contains('잠겨')),
      ),
    );
    await tester.pump();
    await tester.pump(const Duration(seconds: 1));
    await pumpWork(tester);
    await failed;
    expect(api.requested, ['shutdown']);
  });

  testWidgets(
    'A 종료 can be asked over a 다시 시작 that hangs; one the PC does not carry out either says so on the card',
    (tester) async {
      final api = HangingPcBroker();
      await login(tester, api);
      await shutDownOverHangingRestart(tester, api);
    },
  );

  testWidgets('A Host that announced nothing gets no ⏻ while online', (
    tester,
  ) async {
    final api = PcBroker()..assigned = [pc(actions: const {})];
    await login(tester, api);
    expect(find.byKey(const Key('desktop-power-$pcId')), findsNothing);
  });

  testWidgets(
    '켜기 without a wake address explains why in one line, with what WOL needs behind 자세히',
    (tester) async {
      final api = PcBroker()
        ..assigned = [pc(online: false, actions: const {}, wake: false)];
      await login(tester, api);
      await tester.tap(find.byKey(const Key('desktop-power-$pcId')));
      await pumpWork(tester);
      expect(find.byKey(const Key('power-shutdown-$pcId')), findsNothing);
      await tester.tap(find.byKey(const Key('power-start-$pcId')));
      await pumpWork(tester);
      expect(find.text('로컬 PC를 켜지 못했어요'), findsOneWidget);
      expect(find.text('서버가 로컬 PC의 랜카드 정보를 아직 받지 못했어요.'), findsOneWidget);
      expect(find.textContaining('Wake-on-LAN'), findsNothing);
      await tester.tap(find.byKey(const Key('pc-wake-details')));
      await pumpWork(tester);
      expect(find.textContaining('Wake-on-LAN'), findsOneWidget);
      expect(api.requested, isEmpty, reason: 'Nothing is sent.');
    },
  );

  test(
    'wake-relay-v1: the list names who would send the wake signal, and "nobody" is known before asking',
    () {
      PcPowerState state(Object? sender) => BrokerDesktop.fromJson(
        pcJson(
          online: false,
          pcPower: {
            'protocol': 'pc-power-v1',
            'actions': ['start'],
            'wake': true,
            'wakeSender': ?sender,
            'busy': false,
          },
        ),
      ).pcPower;
      expect(
        [for (final sender in ['server', 'host', 'none']) state(sender).wakeSender],
        ['server', 'host', 'none'],
      );
      for (final other in <Object?>[null, 'router', 7, true]) {
        expect(state(other).wakeSender, isNull, reason: '$other');
        expect(state(other).supported, isTrue, reason: '$other');
      }
      // A server before wake-relay-v1 names nobody: it is asked, as before.
      expect(
        [for (final sender in <Object?>['server', 'host', null]) state(sender).wakeRefusal],
        [null, null, null],
      );
      expect(state('none').wakeRefusal, 'pc_wake_no_sender');
      expect(
        const PcPowerState(supported: true, wakeSender: 'server').wakeRefusal,
        'pc_wake_unavailable',
        reason: 'No wake address comes first.',
      );
      final nobody = machineFromBroker(
        pc(online: false, actions: const {'start'}, wakeSender: 'none'),
      );
      expect(nobody.canStart, isTrue, reason: '켜기 stays, and answers with why.');
      expect(nobody.pcPowerRefusal('start'), 'pc_wake_no_sender');
      final relayed = machineFromBroker(
        pc(online: false, actions: const {'start'}, wakeSender: 'host'),
      );
      expect(relayed.pcPowerRefusal('start'), isNull);
    },
  );

  test(
    'Why nobody would send is told as the server tells it: the PC\'s Host is too old, its network is not known yet, or no desktop on it is on',
    () {
      PcPowerState state(Object? sender, Object? network) => BrokerDesktop.fromJson(
        pcJson(
          online: false,
          pcPower: {
            'protocol': 'pc-power-v1',
            'actions': ['start'],
            'wake': true,
            'wakeSender': ?sender,
            'wakeNetwork': ?network,
            'busy': false,
          },
        ),
      ).pcPower;
      expect(
        [
          for (final network in <Object?>['untold', 'none', 'known', null, 'lan', 3])
            state('none', network).wakeRefusal,
        ],
        [
          'pc_wake_host_old',
          'pc_wake_no_network',
          'pc_wake_no_sender',
          'pc_wake_no_sender',
          'pc_wake_no_sender',
          'pc_wake_no_sender',
        ],
        reason: 'A server that does not say why, or says something else, reads as nobody to send.',
      );
      // The reason counts only while nobody would send.
      for (final sender in <Object?>['server', 'host', null]) {
        expect(state(sender, 'untold').wakeRefusal, isNull, reason: '$sender');
      }
      expect(
        const PcPowerState(supported: true, wakeSender: 'none', wakeNetwork: 'untold').wakeRefusal,
        'pc_wake_unavailable',
        reason: 'No wake address comes first.',
      );
      final old = machineFromBroker(
        pc(online: false, actions: const {'start'}, wakeSender: 'none', wakeNetwork: 'untold'),
      );
      expect(old.pcPowerRefusal('start'), 'pc_wake_host_old');
      // Each reason has its own line (read here in the test's language, Korean).
      final lines = {
        for (final code in ['pc_wake_no_sender', 'pc_wake_host_old', 'pc_wake_no_network', 'pc_wake_unavailable'])
          pcWakeFailure(code),
      };
      expect(lines.length, 4);
      expect(lines.contains(null), isFalse);
    },
  );

  for (final (network, line) in [
    ('untold', '로컬 PC의 Host가 오래됐어요. 직접 한 번 켜서 Host를 업데이트해 주세요.'),
    ('none', '서버가 로컬 PC의 네트워크를 아직 몰라요. 유선 랜에 연결한 채 직접 한 번 켜 주세요.'),
  ]) {
    testWidgets(
      '켜기 on a PC whose network the server cannot use ($network) says what to do and asks the server nothing',
      (tester) async {
        final api = PcBroker()
          ..assigned = [
            pc(
              online: false,
              actions: const {'start'},
              wakeSender: 'none',
              wakeNetwork: network,
            ),
          ];
        await login(tester, api);
        await tester.tap(find.byKey(const Key('desktop-power-$pcId')));
        await pumpWork(tester);
        await tester.tap(find.byKey(const Key('power-start-$pcId')));
        await pumpWork(tester);
        expect(find.text('로컬 PC를 켤까요?'), findsNothing);
        expect(find.text('로컬 PC를 켜지 못했어요'), findsOneWidget);
        expect(find.text(line), findsOneWidget);
        expect(
          find.text('지금은 켜기 신호를 대신 보내 줄 데스크톱이 없어요.'),
          findsNothing,
        );
        expect(api.requested, isEmpty, reason: 'Nothing is sent.');
        // The press leaves one record with why (it reaches no server route).
        expect(api.refused, [
          (
            pcId,
            'start',
            network == 'untold' ? 'pc_wake_host_old' : 'pc_wake_no_network',
          ),
        ]);
      },
    );
  }

  testWidgets(
    '켜기 with nobody to send the signal explains why and asks the server nothing',
    (tester) async {
      final api = PcBroker()
        ..assigned = [
          pc(online: false, actions: const {'start'}, wakeSender: 'none'),
        ];
      await login(tester, api);
      await tester.tap(find.byKey(const Key('desktop-power-$pcId')));
      await pumpWork(tester);
      await tester.tap(find.byKey(const Key('power-start-$pcId')));
      await pumpWork(tester);
      expect(find.text('로컬 PC를 켤까요?'), findsNothing);
      expect(find.text('로컬 PC를 켜지 못했어요'), findsOneWidget);
      expect(
        find.text('지금은 켜기 신호를 대신 보내 줄 데스크톱이 없어요.'),
        findsOneWidget,
      );
      await tester.tap(find.byKey(const Key('pc-wake-details')));
      await pumpWork(tester);
      // The points are one list in the dialog, each behind its mark.
      expect(
        find.textContaining(
          '서버나 켜져 있는 다른 데스크톱이 로컬 PC와 같은 네트워크(같은 공유기·스위치)에 있어야 해요.',
        ),
        findsOneWidget,
      );
      expect(api.requested, isEmpty, reason: 'Nothing is sent.');
      expect(api.refused, [(pcId, 'start', 'pc_wake_no_sender')]);
    },
  );

  testWidgets(
    '켜기 through a Host on the PC\'s network asks as usual',
    (tester) async {
      final api = PcBroker()
        ..assigned = [
          pc(online: false, actions: const {'start'}, wakeSender: 'host'),
        ];
      await login(tester, api);
      await tester.tap(find.byKey(const Key('desktop-power-$pcId')));
      await pumpWork(tester);
      await tester.tap(find.byKey(const Key('power-start-$pcId')));
      await pumpWork(tester);
      expect(find.text('로컬 PC를 켤까요?'), findsOneWidget);
      await tester.tap(find.byKey(const Key('confirm-power-start-$pcId')));
      await tester.pump();
      expect(api.requested, ['start']);
      await tester.pump(const Duration(seconds: 1));
      await pumpWork(tester);
      expect(api.refused, isEmpty, reason: 'An asked 켜기 is the server\'s to record.');
    },
  );

  testWidgets('켜기 that times out shows the wake help instead of a generic error', (
    tester,
  ) async {
    final api = PcBroker()
      ..assigned = [pc(online: false, actions: const {'start'})]
      ..finalExit = 'wake_timeout';
    await login(tester, api);
    await tester.tap(find.byKey(const Key('desktop-power-$pcId')));
    await pumpWork(tester);
    await tester.tap(find.byKey(const Key('power-start-$pcId')));
    await pumpWork(tester);
    expect(find.text('로컬 PC를 켤까요?'), findsOneWidget);
    await tester.tap(find.byKey(const Key('confirm-power-start-$pcId')));
    await tester.pump();
    expect(api.requested, ['start']);
    await tester.pump(const Duration(seconds: 1));
    await pumpWork(tester);
    expect(find.text('로컬 PC를 켜지 못했어요'), findsOneWidget);
    expect(find.text('켜기 신호를 보냈지만 4분 안에 켜지지 않았어요.'), findsOneWidget);
  });
}
