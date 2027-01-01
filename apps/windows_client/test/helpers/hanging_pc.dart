import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/models/stream_options.dart' show RemoteMonitor;

import 'pump_work.dart';

const hangingPcId = 'pc-a1234567-89ab-cdef-8123-0123456789ab';

/// A server with one local PC whose Windows takes what it is asked and does
/// nothing by itself: a request stays as the test last told it ([tell]).
mixin HangingPc on BrokerApi {
  /// Who would wake it once it is off, as the list tells (wake-relay-v1).
  String? wakeSender;

  /// Every request so far, as the server has it now.
  final tasks = <BrokerPowerTask>[];
  List<String> get asked => [for (final task in tasks) task.action];

  /// The one the desktop list tells of; it may be behind [tasks].
  BrokerPowerTask? listed;

  void tell(
    int request,
    String status, [
    String? exitStatus,
    bool canForce = false,
  ]) =>
      tasks[request] = BrokerPowerTask(
        id: tasks[request].id,
        desktopId: hangingPcId,
        action: tasks[request].action,
        status: status,
        exitStatus: exitStatus,
        checkedAt: DateTime.utc(2026, 12, 27, 3),
        canForce: canForce,
      );

  @override
  Future<List<BrokerDesktop>> desktops(String token) async => [
    BrokerDesktop(
      id: hangingPcId,
      name: 'TOWER-PC',
      kind: 'pc',
      description: '',
      os: 'Windows',
      status: 'ready',
      canConnect: true,
      localPcApproved: true,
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
      power: const BrokerPowerSnapshot(state: 'running', stale: false),
      pcPower: PcPowerState(
        supported: true,
        actions: const {'shutdown', 'reboot'},
        wake: true,
        wakeSender: wakeSender,
      ),
      powerTask: listed,
      powerBusy: listed?.isActive == true,
    ),
  ];

  @override
  Future<BrokerPowerResult> requestPower(
    String token,
    String desktopId,
    String action,
  ) async {
    tasks.add(
      BrokerPowerTask(
        id: '6f1b4f7e-2c9d-4b8a-9e3f-00000000000${tasks.length}',
        desktopId: desktopId,
        action: action,
        status: 'submitted',
      ),
    );
    return _result(tasks.last);
  }

  @override
  Future<BrokerPowerResult> power(
    String token,
    String desktopId, {
    String? taskId,
  }) async => _result(tasks.singleWhere((task) => task.id == taskId));

  BrokerPowerResult _result(BrokerPowerTask task) => BrokerPowerResult(
    power: const BrokerPowerSnapshot(state: 'running', stale: false),
    task: task,
  );
}

/// A 다시 시작 that hangs and a 종료 pressed over it that hangs too, through
/// the signed-in app: when the second can be asked, what the card says
/// meanwhile, and what is left when the server gives up.
Future<void> shutDownOverHangingRestart(
  WidgetTester tester,
  HangingPc api,
) async {
  Finder row(String action) => find.byKey(Key('power-$action-$hangingPcId'));
  Future<void> open() async {
    await tester.tap(find.byKey(const Key('desktop-power-$hangingPcId')));
    await pumpWork(tester);
  }

  Future<void> press(String action) async {
    await open();
    await tester.tap(row(action));
    await pumpWork(tester);
    await tester.tap(find.byKey(Key('confirm-power-$action-$hangingPcId')));
    await tester.pump();
    await tester.pump(const Duration(milliseconds: 300));
  }

  /// 종료 and 다시 시작, as the ⏻ menu has them now.
  Future<List<bool>> offered() async {
    await open();
    final rows = [
      for (final action in ['shutdown', 'reboot'])
        tester.widget<MenuItemButton>(row(action)).onPressed != null,
    ];
    await tester.tapAt(const Offset(4, 4));
    await pumpWork(tester);
    return rows;
  }

  Future<void> polled() async {
    await tester.pump(const Duration(seconds: 1));
    await tester.pump(const Duration(milliseconds: 100));
  }

  await press('reboot');
  expect(api.asked, ['reboot']);
  expect(await offered(), [false, false], reason: 'Windows has not answered.');

  api.tell(0, 'running');
  api.listed = api.tasks[0];
  await polled();
  expect(find.text('데스크톱을 다시 시작하는 중이에요'), findsOneWidget);
  expect(await offered(), [true, true], reason: 'It hangs: 종료 may be tried.');

  await press('shutdown');
  expect(api.asked, ['reboot', 'shutdown']);
  // The list still tells of the 다시 시작.
  expect(await offered(), [false, false], reason: 'One at a time is asked.');

  api.tell(0, 'superseded');
  api.tell(1, 'running');
  await polled();
  expect(find.text('데스크톱을 종료하는 중이에요'), findsOneWidget);
  expect(find.byType(SnackBar), findsNothing, reason: 'Nothing has ended yet.');

  api.tell(1, 'stopped', 'windows_still_on');
  api.listed = api.tasks[1];
  await polled();
  await pumpWork(tester);
  const said =
      '요청을 받고도 로컬 PC가 꺼지지 않았어요.\n'
      '본체 화면에 저장을 묻는 창이 있나 보세요.';
  expect(
    find.descendant(of: find.byType(SnackBar), matching: find.text(said)),
    findsOneWidget,
  );
  expect(find.text('종료하지 못했어요'), findsOneWidget);
  expect(api.asked, ['reboot', 'shutdown'], reason: 'Nothing is asked again.');
  await tester.tap(find.byKey(const Key('stream-state-$hangingPcId')));
  await pumpWork(tester);
  expect(
    tester.widget<Text>(find.byKey(const Key('readiness-detail-0'))).data,
    '$said\n반응이 없으면 본체 전원을 길게 누르세요.',
  );
  await tester.tap(find.byKey(const Key('close-readiness')));
  await pumpWork(tester);
  expect(await offered(), [true, true]);
  expect(tester.takeException(), isNull);
}
