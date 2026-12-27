import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';

import 'dart:async';

import 'package:multitap_client/app.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/models/desktop_organize.dart';
import 'package:multitap_client/models/stream_options.dart';
import 'package:multitap_client/ui/workspace_shell.dart';

import 'auth_flow_test.dart' show TestBroker;
import 'power_api_test.dart' show taskId;
import 'helpers/pump_work.dart';

BrokerDesktop desktop({
  String state = 'stopped',
  bool stale = false,
  bool taskBusy = false,
  bool canForceStop = false,
}) => BrokerDesktop(
  id: 'qa-vm',
  name: 'QA VM',
  kind: 'vm',
  description: '',
  os: 'Windows',
  status: 'host_offline',
  canConnect: false,
  power: BrokerPowerSnapshot(
    state: state,
    stale: stale,
    checkedAt: DateTime.utc(2026, 10, 22),
  ),
  powerBusy: taskBusy,
  powerCanForceStop: canForceStop,
);

class PowerBroker extends TestBroker {
  int submitted = 0, polls = 0, reads = 0;
  String? action;
  bool failTask = false;
  @override
  Future<List<BrokerDesktop>> desktops(String token) async {
    reads++;
    return super.desktops(token);
  }

  @override
  Future<BrokerPowerResult> requestPower(
    String token,
    String id,
    String action,
  ) async {
    if (token != 'test-token' || id != 'qa-vm') {
      throw StateError('Unexpected fixture identity.');
    }
    submitted++;
    this.action = action;
    return BrokerPowerResult(
      power: const BrokerPowerSnapshot(state: 'stopped', stale: false),
      task: const BrokerPowerTask(
        id: taskId,
        desktopId: 'qa-vm',
        action: 'start',
        status: 'submitted',
      ),
    );
  }

  @override
  Future<BrokerPowerResult> power(
    String token,
    String id, {
    String? taskId,
  }) async {
    polls++;
    if (taskId == null) throw StateError('Task ID is required.');
    assigned = [desktop(state: failTask ? 'stopped' : 'running')];
    return BrokerPowerResult(
      power: BrokerPowerSnapshot(
        state: failTask ? 'stopped' : 'running',
        stale: false,
      ),
      task: BrokerPowerTask(
        id: taskId,
        desktopId: 'qa-vm',
        action: 'start',
        status: 'stopped',
        exitStatus: failTask ? 'ERROR' : 'OK',
      ),
    );
  }
}

/// A frozen Windows: the broker cuts the power after a minute, and its task
/// stays one restart that takes longer than an ordinary one.
class CycleBroker extends PowerBroker {
  CycleBroker({this.pollsNeeded = 150, this.exitStatus = 'OK'});
  final int pollsNeeded;
  final String exitStatus;
  static BrokerDesktop frozen() => BrokerDesktop(
    id: 'qa-vm',
    name: 'QA VM',
    kind: 'vm',
    description: '',
    os: 'Windows',
    status: 'host_offline',
    canConnect: false,
    hostConnected: false,
    power: BrokerPowerSnapshot(
      state: 'running',
      stale: false,
      checkedAt: DateTime.utc(2026, 12, 19),
    ),
    vmState: 'host_lost',
    vmStateReason: 'windows_not_responding',
    powerCanCycle: true,
  );

  BrokerPowerResult _answer(String status, [String? exit]) => BrokerPowerResult(
    power: const BrokerPowerSnapshot(state: 'running', stale: false),
    task: BrokerPowerTask(
      id: taskId,
      desktopId: 'qa-vm',
      action: 'reboot',
      status: status,
      exitStatus: exit,
    ),
  );

  @override
  Future<BrokerPowerResult> requestPower(
    String token,
    String id,
    String action,
  ) async {
    submitted++;
    this.action = action;
    return _answer('submitted');
  }

  @override
  Future<BrokerPowerResult> power(
    String token,
    String id, {
    String? taskId,
  }) async => ++polls < pollsNeeded
      ? _answer('running')
      : _answer('stopped', exitStatus);
}

class ForcedStopBroker extends PowerBroker {
  final delayedShutdown = Completer<BrokerPowerResult>();
  final actions = <String>[];
  int shutdownPolls = 0;
  static const forcedId = '514c03e4-5595-4d77-a075-f6a61cfc4e8b';
  @override
  Future<BrokerPowerResult> requestPower(
    String token,
    String id,
    String action,
  ) async {
    actions.add(action);
    return BrokerPowerResult(
      power: const BrokerPowerSnapshot(state: 'running', stale: false),
      canForceStop: action == 'shutdown',
      task: BrokerPowerTask(
        id: action == 'shutdown' ? taskId : forcedId,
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
  }) async {
    if (taskId != forcedId) {
      shutdownPolls++;
      return delayedShutdown.future;
    }
    assigned = [desktop(state: 'stopped')];
    return BrokerPowerResult(
      power: const BrokerPowerSnapshot(state: 'stopped', stale: false),
      task: BrokerPowerTask(
        id: forcedId,
        desktopId: id,
        action: 'stop',
        status: 'stopped',
        exitStatus: 'OK',
      ),
    );
  }
}

/// A broker whose list carries this account's last power task with its end
/// until the next one, as the server does.
class ReportingBroker extends PowerBroker {
  ReportingBroker({required this.running, required this.exit});

  /// The desktop runs with its Host connected, or is off.
  bool running;

  /// How the next task ends.
  String exit;
  BrokerPowerTask? task;
  DateTime? lastUsedAt;
  static final ended = DateTime.utc(2026, 12, 27, 3);

  BrokerPowerSnapshot get _power => BrokerPowerSnapshot(
    state: running ? 'running' : 'stopped',
    stale: false,
    checkedAt: ended,
  );

  BrokerPowerTask _task(String status, [String? exitStatus]) =>
      BrokerPowerTask(
        id: taskId,
        desktopId: 'qa-vm',
        action: action!,
        status: status,
        exitStatus: exitStatus,
        checkedAt: ended,
      );

  @override
  Future<List<BrokerDesktop>> desktops(String token) async => [
    BrokerDesktop(
      id: 'qa-vm',
      name: 'QA VM',
      kind: 'vm',
      description: '',
      os: 'Windows',
      status: running ? 'ready' : 'host_offline',
      canConnect: running,
      hostConnected: running,
      virtualMonitorControl: true,
      display: const VirtualDisplayState(
        supported: true,
        activeCount: 1,
        stale: false,
      ),
      monitors: const [
        RemoteMonitor(id: '0', width: 1920, height: 1080, primary: true),
      ],
      power: _power,
      powerTask: task,
      organize: DesktopOrganize(supported: true, lastUsedAt: lastUsedAt),
    ),
  ];

  @override
  Future<BrokerPowerResult> requestPower(
    String token,
    String id,
    String action,
  ) async {
    submitted++;
    this.action = action;
    return BrokerPowerResult(power: _power, task: _task('submitted'));
  }

  @override
  Future<BrokerPowerResult> power(
    String token,
    String id, {
    String? taskId,
  }) async {
    if (exit == 'OK') running = action == 'start';
    return BrokerPowerResult(power: _power, task: task = _task('stopped', exit));
  }
}

void main() {
  Future<void> login(WidgetTester tester, PowerBroker api) async {
    tester.view.physicalSize = const Size(1440, 900);
    tester.view.devicePixelRatio = 1;
    addTearDown(tester.view.resetPhysicalSize);
    addTearDown(tester.view.resetDevicePixelRatio);
    await tester.pumpWidget(
      MultitapApp(
        api: api,
        serverOrigin: Uri.parse('https://cloud.example.com'),
      ),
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
    '정지 replaces the clients own unfinished 종료 when the broker allows it; the shutdown polling ends quietly',
    (tester) async {
      final api = ForcedStopBroker()
        ..assigned = [desktop(state: 'running', canForceStop: true)];
      await login(tester, api);
      var workspace = tester.widget<WorkspaceShell>(
        find.byType(WorkspaceShell),
      );
      expect(workspace.machines.single.canStop, isTrue);
      final shutdown = workspace.onPower!('qa-vm', 'shutdown');
      await tester.pump();
      await tester.pump(const Duration(seconds: 1));
      expect(api.shutdownPolls, 1);
      // The broker's answer allows the stop over this account's shutdown.
      workspace = tester.widget<WorkspaceShell>(find.byType(WorkspaceShell));
      expect(workspace.machines.single.powerBusy, isTrue);
      expect(workspace.machines.single.canStop, isTrue);
      expect(workspace.machines.single.canShutdown, isFalse);
      await expectLater(
        workspace.onPower!('qa-vm', 'reboot'),
        throwsA(
          isA<BrokerException>().having(
            (e) => e.code,
            'code',
            'power_in_progress',
          ),
        ),
      );
      final stop = workspace.onPower!('qa-vm', 'stop');
      await tester.pump();
      await tester.pump(const Duration(seconds: 1));
      await tester.pump();
      await stop;
      expect(api.actions, ['shutdown', 'stop']);
      // The old shutdown poll answers late; its request ends as superseded
      // (the shell shows nothing for it) and changes nothing.
      api.delayedShutdown.complete(
        const BrokerPowerResult(
          power: BrokerPowerSnapshot(state: 'stopped', stale: false),
          task: BrokerPowerTask(
            id: taskId,
            desktopId: 'qa-vm',
            action: 'shutdown',
            status: 'superseded',
          ),
        ),
      );
      await expectLater(
        shutdown,
        throwsA(
          isA<BrokerException>().having(
            (e) => e.code,
            'code',
            'power_superseded',
          ),
        ),
      );
      await pumpWork(tester);
      workspace = tester.widget<WorkspaceShell>(find.byType(WorkspaceShell));
      expect(api.actions, ['shutdown', 'stop']);
      expect(workspace.machines.single.powerState, 'stopped');
      expect(workspace.machines.single.powerBusy, isFalse);
      expect(workspace.machines.single.canStop, isFalse);
    },
  );
  testWidgets(
    'The tile ⏻ menu stops a running VM with one confirmed stop request',
    (tester) async {
      final api = PowerBroker()
        ..assigned = [desktop(state: 'running', canForceStop: true)];
      await login(tester, api);
      await tester.tap(find.byKey(const Key('desktop-power-qa-vm')));
      await pumpWork(tester);
      await tester.tap(find.byKey(const Key('power-stop-qa-vm')));
      await pumpWork(tester);
      expect(api.submitted, 0, reason: '정지 asks first.');
      expect(find.text('데스크톱을 정지할까요?'), findsOneWidget);
      await tester.tap(find.byKey(const Key('confirm-power-stop-qa-vm')));
      await tester.pump();
      expect(api.submitted, 1);
      expect(api.action, 'stop');
      await tester.pump(const Duration(seconds: 1));
      await pumpWork(tester);
    },
  );
  testWidgets(
    'Without the broker stop permission (an older broker) the app refuses stop before sending',
    (tester) async {
      final api = PowerBroker()..assigned = [desktop(state: 'running')];
      await login(tester, api);
      final workspace = tester.widget<WorkspaceShell>(
        find.byType(WorkspaceShell),
      );
      expect(workspace.machines.single.canStop, isFalse);
      expect(workspace.machines.single.canShutdown, isTrue);
      await expectLater(
        workspace.onPower!('qa-vm', 'stop'),
        throwsA(
          isA<BrokerException>().having(
            (e) => e.code,
            'code',
            'invalid_power_action',
          ),
        ),
      );
      for (final action in ['reset', 'suspend']) {
        await expectLater(
          workspace.onPower!('qa-vm', action),
          throwsA(
            isA<BrokerException>().having(
              (e) => e.code,
              'code',
              'invalid_power_action',
            ),
          ),
        );
      }
      expect(api.submitted, 0);
    },
  );
  testWidgets(
    'The tile power button reboots a running VM through the signed-in app (one confirmed request)',
    (tester) async {
      final api = PowerBroker()..assigned = [desktop(state: 'running')];
      await login(tester, api);
      await tester.tap(find.byKey(const Key('desktop-power-qa-vm')));
      await pumpWork(tester);
      final reboot = tester.widget<MenuItemButton>(
        find.byKey(const Key('power-reboot-qa-vm')),
      );
      expect(reboot.onPressed, isNotNull, reason: 'Reboot must be offered.');
      await tester.tap(find.byKey(const Key('power-reboot-qa-vm')));
      await pumpWork(tester);
      expect(api.submitted, 0, reason: 'Reboot asks first.');
      await tester.tap(find.byKey(const Key('confirm-power-reboot-qa-vm')));
      await tester.pump();
      expect(api.submitted, 1);
      expect(api.action, 'reboot');
      await tester.pump(const Duration(seconds: 1));
      await pumpWork(tester);
    },
  );
  testWidgets(
    'The signed-in app sends 다시 시작 beside an open Console, and refuses one meanwhile being opened with that reason',
    (tester) async {
      BrokerDesktop console(String? changing) => BrokerDesktop(
        id: 'qa-vm',
        name: 'QA VM',
        kind: 'vm',
        description: '',
        os: 'Windows',
        status: 'ready',
        canConnect: false,
        hostConnected: true,
        consoleInUse: true,
        display: VirtualDisplayState.fromJson({
          'supported': false,
          'activeCount': null,
          'checkedAt': null,
          'stale': true,
          'busy': true,
          'changing': changing,
          'operation': null,
          'error': null,
        }),
        power: BrokerPowerSnapshot(
          state: 'running',
          stale: false,
          checkedAt: DateTime.utc(2026, 12, 27),
        ),
        powerCanForceStop: true,
      );
      final api = PowerBroker()..assigned = [console('console')];
      await login(tester, api);
      WorkspaceShell shell() =>
          tester.widget<WorkspaceShell>(find.byType(WorkspaceShell));
      await expectLater(
        shell().onPower!('qa-vm', 'reboot'),
        throwsA(
          isA<BrokerException>()
              .having((e) => e.code, 'code', 'display_busy')
              .having((e) => e.reason, 'reason', 'console'),
        ),
      );
      expect(api.submitted, 0);
      api.assigned = [console(null)];
      shell().onRefresh();
      await pumpWork(tester);
      await tester.tap(find.byKey(const Key('desktop-power-qa-vm')));
      await pumpWork(tester);
      await tester.tap(find.byKey(const Key('power-reboot-qa-vm')));
      await pumpWork(tester);
      await tester.tap(find.byKey(const Key('confirm-power-reboot-qa-vm')));
      await tester.pump();
      expect(api.submitted, 1);
      expect(api.action, 'reboot');
      await tester.pump(const Duration(seconds: 1));
      await pumpWork(tester);
    },
  );
  testWidgets(
    'The restart of a frozen Windows is followed past two minutes, shown as a restart, and only its end is told',
    (tester) async {
      final api = CycleBroker()..assigned = [CycleBroker.frozen()];
      await login(tester, api);
      await tester.tap(find.byKey(const Key('attention-qa-vm')));
      await pumpWork(tester);
      await tester.tap(
        find.byKey(const Key('confirm-power-power-cycle-qa-vm')),
      );
      await tester.pump();
      expect(api.action, 'power-cycle');
      final workspace = tester.widget<WorkspaceShell>(
        find.byType(WorkspaceShell),
      );
      expect(workspace.machines.single.powerAction, 'reboot');
      for (var second = 0; second < 140; second++) {
        await tester.pump(const Duration(seconds: 1));
      }
      expect(api.polls, greaterThan(125));
      expect(find.textContaining('확인하지 못했어요'), findsNothing);
      expect(find.text('QA VM 다시 시작 작업이 완료됐어요.'), findsNothing);
      for (var second = 0; second < 12; second++) {
        await tester.pump(const Duration(seconds: 1));
      }
      expect(find.text('QA VM 다시 시작 작업이 완료됐어요.'), findsOneWidget);
      expect(api.submitted, 1);
      await pumpWork(tester);
    },
  );
  testWidgets(
    'A restart Windows did not take says the desktop is still on and names 정지',
    (tester) async {
      final api = CycleBroker(
        pollsNeeded: 1,
        exitStatus: 'VM quit/powerdown failed - got timeout',
      )..assigned = [desktop(state: 'running')];
      await login(tester, api);
      await tester.tap(find.byKey(const Key('desktop-power-qa-vm')));
      await pumpWork(tester);
      await tester.tap(find.byKey(const Key('power-reboot-qa-vm')));
      await pumpWork(tester);
      await tester.tap(find.byKey(const Key('confirm-power-reboot-qa-vm')));
      await tester.pump(const Duration(seconds: 2));
      await pumpWork(tester);
      expect(api.action, 'reboot');
      expect(
        find.text('Windows가 꺼지지 않아서 아직 켜져 있어요.\n멈춘 것 같으면 전원 메뉴에서 정지를 누르세요.'),
        findsOneWidget,
      );
    },
  );
  testWidgets(
    'A dialog opening over an open tile menu or account menu closes that menu first',
    (tester) async {
      final api = PowerBroker()..assigned = [desktop(state: 'running')];
      await login(tester, api);
      await tester.tap(find.byKey(const Key('desktop-power-qa-vm')));
      await pumpWork(tester);
      expect(find.byKey(const Key('power-reboot-qa-vm')), findsOneWidget);
      final context = tester.element(find.byType(WorkspaceShell));
      unawaited(
        showDialog<void>(
          context: context,
          builder: (_) => const AlertDialog(key: Key('fixture-dialog')),
        ),
      );
      await pumpWork(tester);
      expect(find.byKey(const Key('fixture-dialog')), findsOneWidget);
      expect(find.byKey(const Key('power-reboot-qa-vm')), findsNothing);
      Navigator.of(tester.element(find.byKey(const Key('fixture-dialog')))).pop();
      await pumpWork(tester);
      // The account menu is closed the same way.
      await tester.tap(find.byKey(const Key('workspace-account')));
      await pumpWork(tester);
      expect(find.byKey(const Key('sign-out')), findsOneWidget);
      unawaited(
        showDialog<void>(
          context: context,
          builder: (_) => const AlertDialog(key: Key('fixture-dialog')),
        ),
      );
      await pumpWork(tester);
      expect(find.byKey(const Key('fixture-dialog')), findsOneWidget);
      expect(find.byKey(const Key('sign-out')), findsNothing);
      expect(tester.takeException(), isNull);
    },
  );
  testWidgets(
    'A ready running VM (host connected, one virtual monitor) reboots from the tile power button',
    (tester) async {
      final api = PowerBroker()
        ..assigned = [
          BrokerDesktop(
            id: 'qa-vm',
            name: 'QA VM',
            kind: 'vm',
            description: '',
            os: 'Windows',
            status: 'ready',
            canConnect: true,
            hostConnected: true,
            virtualMonitorControl: true,
            display: const VirtualDisplayState(
              supported: true,
              activeCount: 1,
              stale: false,
            ),
            monitors: const [
              RemoteMonitor(id: '0', width: 1920, height: 1080, primary: true),
            ],
            power: BrokerPowerSnapshot(
              state: 'running',
              stale: false,
              checkedAt: DateTime.utc(2026, 10, 22),
            ),
          ),
        ];
      await login(tester, api);
      await tester.tap(find.byKey(const Key('desktop-power-qa-vm')));
      await pumpWork(tester);
      expect(
        tester
            .widget<MenuItemButton>(find.byKey(const Key('power-reboot-qa-vm')))
            .onPressed,
        isNotNull,
      );
      await tester.tap(find.byKey(const Key('power-reboot-qa-vm')));
      await pumpWork(tester);
      await tester.tap(find.byKey(const Key('confirm-power-reboot-qa-vm')));
      await tester.pump();
      expect(api.submitted, 1);
      expect(api.action, 'reboot');
      await tester.pump(const Duration(seconds: 1));
      await pumpWork(tester);
    },
  );
  testWidgets(
    'A fresh stopped VM is powered on from 켜기 after one question, once, without connecting',
    (t) async {
      final api = PowerBroker()..assigned = [desktop()];
      await login(t, api);
      expect(find.text('켜기'), findsWidgets);
      expect(find.text('켜고 연결'), findsNothing);
      await t.tap(find.byKey(const Key('start-qa-vm')));
      await pumpWork(t);
      expect(find.text('데스크톱을 켤까요?'), findsOneWidget);
      // Beside it stands 켜고 연결 (start_then_connect_test.dart).
      expect(find.byKey(const Key('confirm-power-connect-qa-vm')), findsOneWidget);
      expect(api.submitted, 0, reason: 'The main action asks once first.');
      await t.tap(find.byKey(const Key('confirm-power-start-qa-vm')));
      await t.pump();
      expect(api.submitted, 1);
      expect(api.action, 'start');
      await t.pump(const Duration(seconds: 1));
      await pumpWork(t);
      expect(api.submitted, 1);
      expect(
        t
            .widget<WorkspaceShell>(find.byType(WorkspaceShell))
            .machines
            .single
            .powerState,
        'running',
        reason: 'The state follows the broker without pressing 새로고침.',
      );
      expect(find.byKey(const Key('cancel-start-qa-vm')), findsNothing);
    },
  );  testWidgets(
    'App submits once, prevents duplicates while pending, polls completion and refreshes actual power state',
    (tester) async {
      final api = PowerBroker()..assigned = [desktop()];
      await login(tester, api);
      var workspace = tester.widget<WorkspaceShell>(
        find.byType(WorkspaceShell),
      );
      expect(workspace.machines.single.canStart, isTrue);
      final operation = workspace.onPower!('qa-vm', 'start');
      await tester.pump();
      workspace = tester.widget<WorkspaceShell>(find.byType(WorkspaceShell));
      expect(workspace.machines.single.powerBusy, isTrue);
      await expectLater(
        workspace.onPower!('qa-vm', 'start'),
        throwsA(
          isA<BrokerException>().having(
            (e) => e.code,
            'code',
            'power_in_progress',
          ),
        ),
      );
      await tester.pump(const Duration(seconds: 1));
      await pumpWork(tester);
      await operation;
      workspace = tester.widget<WorkspaceShell>(find.byType(WorkspaceShell));
      expect(api.submitted, 1);
      expect(api.polls, 1);
      expect(api.reads, greaterThan(1));
      expect(workspace.machines.single.powerState, 'running');
      expect(workspace.machines.single.powerBusy, isFalse);
      expect(workspace.machines.single.canShutdown, isTrue);
    },
  );
  testWidgets(
    'Stale state cannot submit and failed tasks never return success',
    (tester) async {
      final api = PowerBroker()..assigned = [desktop(stale: true)];
      await login(tester, api);
      expect(find.byKey(const Key('start-qa-vm')), findsNothing);
      expect(find.text('VM 켜기'), findsNothing);
      var workspace = tester.widget<WorkspaceShell>(
        find.byType(WorkspaceShell),
      );
      await expectLater(
        workspace.onPower!('qa-vm', 'start'),
        throwsA(
          isA<BrokerException>().having(
            (e) => e.code,
            'code',
            'power_status_unavailable',
          ),
        ),
      );
      expect(api.submitted, 0);
      api.assigned = [desktop()];
      workspace.onRefresh();
      await pumpWork(tester);
      workspace = tester.widget<WorkspaceShell>(find.byType(WorkspaceShell));
      api.failTask = true;
      final failed = expectLater(
        workspace.onPower!('qa-vm', 'start'),
        throwsA(
          isA<BrokerException>().having(
            (e) => e.code,
            'code',
            'power_task_failed',
          ),
        ),
      );
      await tester.pump();
      await tester.pump(const Duration(seconds: 1));
      await pumpWork(tester);
      await failed;
      expect(api.submitted, 1);
      expect(api.polls, 1);
    },
  );

  // The second line of the desktop's card, and what 자세히 says of its power.
  String line(WidgetTester tester) =>
      tester.widget<Text>(find.byKey(const Key('status-detail-qa-vm'))).data!;
  final link = find.byKey(const Key('stream-state-qa-vm'));
  Future<String> reason(WidgetTester tester) async {
    await tester.tap(link);
    await pumpWork(tester);
    final said = tester
        .widget<Text>(find.byKey(const Key('readiness-detail-0')))
        .data!;
    await tester.tap(find.byKey(const Key('close-readiness')));
    await pumpWork(tester);
    return said;
  }

  testWidgets(
    'A 켜기 that failed is told for as long as it takes to read, and stays on the card with its reason until the next one',
    (tester) async {
      final api = ReportingBroker(
        running: false,
        exit: 'VM is locked (backup)',
      );
      await login(tester, api);
      const usual = '‘켜기’를 누르면 데스크톱이 켜져요.';
      expect(line(tester), usual);
      expect(link, findsNothing, reason: 'Nothing failed, nothing new.');

      Future<void> start() async {
        await tester.tap(find.byKey(const Key('start-qa-vm')));
        await pumpWork(tester);
        await tester.tap(find.byKey(const Key('confirm-power-start-qa-vm')));
        await tester.pump();
        expect(find.text('켜지 못했어요'), findsNothing);
        await tester.pump(const Duration(seconds: 1));
        await pumpWork(tester);
      }

      await start();
      final notice = find.descendant(
        of: find.byType(SnackBar),
        matching: find.textContaining('전원 작업을 끝내지 못했어요.'),
      );
      expect(notice, findsOneWidget);
      // Two sentences: more than the four seconds of a short one.
      await tester.pump(const Duration(seconds: 5));
      await pumpWork(tester);
      expect(notice, findsOneWidget);
      await tester.pump(const Duration(seconds: 4));
      await pumpWork(tester);
      expect(notice, findsNothing);

      expect(line(tester), '켜지 못했어요');
      expect(
        await reason(tester),
        '켜지 못했어요\n계속되면 관리자에게 알려 주세요.\n'
        'Proxmox: VM is locked (backup)',
      );

      api.exit = 'OK';
      await start();
      expect(api.submitted, 2);
      expect(find.text('켜지 못했어요'), findsNothing);
      expect(link, findsNothing);
    },
  );
  testWidgets(
    'A 종료 Windows did not follow stays on the ready card with its reason until the desktop is used again',
    (tester) async {
      final api = ReportingBroker(
        running: true,
        exit: 'VM quit/powerdown failed - got timeout',
      );
      await login(tester, api);
      final usual = line(tester);
      expect(usual, startsWith('기본 연결:'));
      expect(link, findsNothing);
      await tester.tap(find.byKey(const Key('desktop-power-qa-vm')));
      await pumpWork(tester);
      await tester.tap(find.byKey(const Key('power-shutdown-qa-vm')));
      await pumpWork(tester);
      await tester.tap(find.byKey(const Key('confirm-power-shutdown-qa-vm')));
      await tester.pump(const Duration(seconds: 1));
      await pumpWork(tester);
      expect(api.action, 'shutdown');

      expect(line(tester), '종료하지 못했어요');
      expect(
        await reason(tester),
        'Windows가 꺼지지 않아서 아직 켜져 있어요.\n'
        '멈춘 것 같으면 전원 메뉴에서 정지를 누르세요.',
      );

      api.lastUsedAt = ReportingBroker.ended.add(const Duration(minutes: 5));
      tester.widget<WorkspaceShell>(find.byType(WorkspaceShell)).onRefresh();
      await pumpWork(tester);
      expect(line(tester), usual);
      expect(link, findsNothing);
    },
  );
}
