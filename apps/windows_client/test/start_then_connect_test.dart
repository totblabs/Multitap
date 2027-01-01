// 켜고 연결: one question powers a desktop on and connects as soon as it is
// ready; 켜기 beside it only powers it on. Widget checks of the Windows
// launcher: no broker, Host or real window.
import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart' show BrokerException;
import 'package:multitap_client/data/session_windows.dart';
import 'package:multitap_client/models/desktop_machine.dart';
import 'package:multitap_client/models/session_display_mode.dart';
import 'package:multitap_client/models/stream_options.dart';
import 'package:multitap_client/models/stream_preparation.dart';
import 'package:multitap_client/ui/app_theme.dart';
import 'package:multitap_client/ui/desktop_readiness.dart';
import 'package:multitap_client/ui/workspace_shell.dart';

DesktopMachine _vm({
  String state = 'running',
  bool hostOnline = false,
  String? vmState,
  String? vmStateReason,
  StreamPreparation? preparation,
  bool busy = false,
}) => DesktopMachine(
  id: 'qa',
  name: 'QA',
  description: '',
  kind: MachineKind.vm,
  streamPreparation: preparation,
  status: state == 'stopped'
      ? MachineStatus.poweredOff
      : vmState == 'ready'
      ? MachineStatus.ready
      : MachineStatus.awaitingHost,
  specification: 'Windows 11 Pro',
  accent: Colors.blue,
  vmState: vmState,
  vmStateReason: vmStateReason,
  hostOnline: state == 'stopped' ? null : hostOnline,
  interactiveSession: vmState == 'ready',
  virtualDisplayReady: vmState == 'ready',
  powerState: state,
  powerStale: false,
  powerBusy: busy,
  powerAction: busy ? 'start' : null,
);

final _off = _vm(state: 'stopped', vmState: 'off');
final _booting = _vm(vmState: 'windows_starting', vmStateReason: 'booting');
final _signingIn = _vm(
  hostOnline: true,
  vmState: 'preparing',
  vmStateReason: 'windows_login',
  preparation: StreamPreparation.login,
);
final _signedOut = _vm(
  hostOnline: true,
  vmState: 'host_wait',
  vmStateReason: 'host_preparing',
  preparation: StreamPreparation.login,
);
final _ready = _vm(hostOnline: true, vmState: 'ready');

/// A PC that woke to its lock screen: its stream can be opened there
/// (lock-stream-v1).
final _lockedPc = DesktopMachine(
  id: 'qa',
  name: 'QA',
  description: '',
  kind: MachineKind.pc,
  status: MachineStatus.ready,
  specification: 'Windows 11 Pro',
  accent: Colors.blue,
  hostOnline: true,
  interactiveSession: true,
  virtualDisplayReady: true,
  windowsLocked: true,
  localPcApproved: true,
);

DesktopMachine _pc({required bool approved}) => DesktopMachine(
  id: 'qa',
  name: 'QA',
  description: '',
  kind: MachineKind.pc,
  status: MachineStatus.awaitingHost,
  specification: 'Windows 11 Pro',
  accent: Colors.blue,
  hostOnline: false,
  localPcApproved: approved,
  pcPower: const PcPowerState(
    supported: true,
    actions: {'start'},
    wake: true,
  ),
);

class _Launcher {
  _Launcher(this.machine);
  DesktopMachine machine;
  final asked = <String>[], opened = <SessionDisplayMode>[];
  var power = Completer<void>();
  bool connects = true;

  /// A 새로고침 that failed: the list is empty and says why.
  String? failed;

  Future<void> _power(String id, String action) {
    asked.add('$id $action');
    return power.future;
  }

  Future<SessionWindowOpenResult?> _open(
    DesktopMachine machine,
    SessionDisplayMode mode,
    StreamOptions options,
  ) async {
    opened.add(mode);
    return const SessionWindowOpenResult(opened: true);
  }

  Future<void> show(WidgetTester tester, [DesktopMachine? next]) async {
    machine = next ?? machine;
    tester.view.devicePixelRatio = 1;
    tester.view.physicalSize = const Size(1440, 900);
    addTearDown(tester.view.reset);
    await tester.pumpWidget(
      MaterialApp(
        theme: buildAppTheme(),
        home: WorkspaceShell(
          onSignOut: () {},
          onRefresh: () {},
          displayName: 'alice',
          serverOrigin: 'https://vdi.example.com',
          localMonitors: 1,
          machines: failed == null ? [machine] : const [],
          error: failed,
          busy: false,
          onPower: _power,
          onOpenWindow: connects ? _open : null,
        ),
      ),
    );
    await settle(tester);
  }

  /// A card at work never settles (its mark turns): bounded pumps only.
  Future<void> settle(WidgetTester tester) async {
    await tester.pump();
    await tester.pump(const Duration(milliseconds: 300));
    await tester.pump();
  }

  Future<void> answer(WidgetTester tester, String key) async {
    await tester.tap(find.byKey(const Key('start-qa')));
    await settle(tester);
    await tester.tap(find.byKey(Key('$key-qa')));
    await settle(tester);
  }

  Future<void> seconds(WidgetTester tester, int count) async {
    for (var i = 0; i < count; i++) {
      await tester.pump(const Duration(seconds: 1));
    }
  }
}

final _waiting = find.byKey(const Key('cancel-start-qa'));

void main() {
  testWidgets(
    '켜고 연결 powers on once and connects once when Windows is ready, without a second question',
    (tester) async {
      final launcher = _Launcher(_off);
      await launcher.show(tester);
      expect(find.text('켜고 연결'), findsNothing, reason: 'the card says 켜기');
      await tester.tap(find.byKey(const Key('start-qa')));
      await launcher.settle(tester);
      expect(find.text('데스크톱을 켤까요?'), findsOneWidget);
      expect(
        find.text('켜고 연결은 Windows가 준비되면 바로 연결해요.'),
        findsOneWidget,
      );
      expect(launcher.asked, isEmpty);
      await tester.tap(find.byKey(const Key('confirm-power-connect-qa')));
      await launcher.settle(tester);
      expect(launcher.asked, ['qa start']);
      expect(_waiting, findsOneWidget);
      // The power task runs, and ends.
      await launcher.show(tester, _vm(state: 'stopped', busy: true));
      expect(_waiting, findsOneWidget);
      launcher.power.complete();
      await launcher.settle(tester);
      for (final step in [_booting, _signingIn]) {
        await launcher.show(tester, step);
        await launcher.seconds(tester, 20);
        expect(_waiting, findsOneWidget);
        expect(launcher.opened, isEmpty);
      }
      await launcher.show(tester, _ready);
      expect(launcher.opened, [SessionDisplayMode.windowed]);
      expect(find.byKey(const Key('connect-confirm-dialog')), findsNothing);
      expect(find.byType(SnackBar), findsNothing);
      expect(_waiting, findsNothing);
      // The next list read does not open it again.
      await launcher.show(tester);
      await launcher.seconds(tester, 3);
      expect(launcher.opened, hasLength(1));
      expect(launcher.asked, hasLength(1));
    },
  );

  testWidgets('Enter in the question is 켜고 연결, Esc sends nothing', (
    tester,
  ) async {
    final launcher = _Launcher(_off);
    await launcher.show(tester);
    await tester.tap(find.byKey(const Key('start-qa')));
    await launcher.settle(tester);
    await tester.sendKeyEvent(LogicalKeyboardKey.escape);
    await launcher.settle(tester);
    expect(find.text('데스크톱을 켤까요?'), findsNothing);
    expect(launcher.asked, isEmpty);
    expect(_waiting, findsNothing);
    await tester.tap(find.byKey(const Key('start-qa')));
    await launcher.settle(tester);
    await tester.sendKeyEvent(LogicalKeyboardKey.enter);
    await launcher.settle(tester);
    expect(launcher.asked, ['qa start']);
    expect(_waiting, findsOneWidget);
    await tester.pumpWidget(const SizedBox());
  });

  testWidgets('켜기 alone never connects', (tester) async {
    final launcher = _Launcher(_off);
    await launcher.show(tester);
    await launcher.answer(tester, 'confirm-power-start');
    launcher.power.complete();
    await launcher.settle(tester);
    expect(launcher.asked, ['qa start']);
    expect(_waiting, findsNothing);
    expect(find.text('QA 켜기 작업이 완료됐어요.'), findsOneWidget);
    await launcher.show(tester, _ready);
    await launcher.seconds(tester, 3);
    expect(launcher.opened, isEmpty);
  });

  testWidgets('A start that fails ends the wait and says why', (tester) async {
    final launcher = _Launcher(_off);
    await launcher.show(tester);
    await launcher.answer(tester, 'confirm-power-connect');
    expect(_waiting, findsOneWidget);
    launcher.power.completeError(const BrokerException('power_no_graphics'));
    await launcher.settle(tester);
    expect(_waiting, findsNothing);
    expect(find.byType(SnackBar), findsOneWidget);
    // Turned on by somebody else a moment later, it does not open by itself.
    await launcher.show(tester, _ready);
    await launcher.seconds(tester, 3);
    expect(launcher.opened, isEmpty);
  });

  testWidgets('취소 on the card ends the wait only: the start goes on', (
    tester,
  ) async {
    final launcher = _Launcher(_off);
    await launcher.show(tester);
    await launcher.answer(tester, 'confirm-power-connect');
    await tester.tap(_waiting);
    await launcher.settle(tester);
    expect(_waiting, findsNothing);
    expect(find.text('자동 연결을 취소했어요.'), findsOneWidget);
    launcher.power.complete();
    await launcher.settle(tester);
    await launcher.show(tester, _ready);
    await launcher.seconds(tester, 3);
    expect(launcher.opened, isEmpty);
    expect(launcher.asked, ['qa start']);
  });

  testWidgets(
    'A desktop that needs a person stops the wait after some seconds and says what to do; one moment of it does not',
    (tester) async {
      final launcher = _Launcher(_off);
      await launcher.show(tester);
      await launcher.answer(tester, 'confirm-power-connect');
      launcher.power.complete();
      await launcher.settle(tester);
      await launcher.show(tester, _signedOut);
      await launcher.seconds(tester, startNeedsPersonSeconds - 2);
      expect(_waiting, findsOneWidget);
      await launcher.show(tester, _signingIn);
      await launcher.seconds(tester, startNeedsPersonSeconds + 5);
      expect(_waiting, findsOneWidget, reason: 'an ordinary step of a boot');
      await launcher.show(tester, _signedOut);
      await launcher.seconds(tester, startNeedsPersonSeconds + 1);
      expect(_waiting, findsNothing);
      expect(find.byKey(const Key('attention-qa')), findsOneWidget);
      expect(find.byType(SnackBar), findsNothing);
      await launcher.show(tester, _ready);
      await launcher.seconds(tester, 3);
      expect(launcher.opened, isEmpty);
    },
  );

  testWidgets('A refresh that fails does not end the wait', (tester) async {
    final launcher = _Launcher(_off);
    await launcher.show(tester);
    await launcher.answer(tester, 'confirm-power-connect');
    launcher.power.complete();
    await launcher.settle(tester);
    await launcher.show(tester, _booting);
    launcher.failed = '서버에 연결하지 못했어요.';
    await launcher.show(tester);
    expect(_waiting, findsNothing, reason: 'there is no list');
    await launcher.seconds(tester, 5);
    launcher.failed = null;
    await launcher.show(tester);
    expect(_waiting, findsOneWidget);
    await launcher.show(tester, _ready);
    expect(launcher.opened, [SessionDisplayMode.windowed]);
  });

  testWidgets('종료 while it waits ends the wait', (tester) async {
    final launcher = _Launcher(_off);
    await launcher.show(tester);
    await launcher.answer(tester, 'confirm-power-connect');
    launcher.power.complete();
    await launcher.settle(tester);
    await launcher.show(tester, _booting);
    expect(_waiting, findsOneWidget);
    await tester.tap(find.byKey(const Key('desktop-power-qa')));
    await launcher.settle(tester);
    await tester.tap(find.byKey(const Key('power-shutdown-qa')));
    await launcher.settle(tester);
    expect(find.byKey(const Key('confirm-power-connect-qa')), findsNothing);
    await tester.tap(find.byKey(const Key('confirm-power-shutdown-qa')));
    await launcher.settle(tester);
    expect(launcher.asked, ['qa start', 'qa shutdown']);
    expect(_waiting, findsNothing);
    await launcher.show(tester, _ready);
    await launcher.seconds(tester, 3);
    expect(launcher.opened, isEmpty);
  });

  testWidgets('After five minutes the wait ends and says so', (tester) async {
    final launcher = _Launcher(_off);
    await launcher.show(tester);
    await launcher.answer(tester, 'confirm-power-connect');
    launcher.power.complete();
    await launcher.settle(tester);
    await launcher.show(tester, _booting);
    await launcher.seconds(tester, 295);
    expect(_waiting, findsOneWidget);
    await launcher.seconds(tester, 10);
    expect(_waiting, findsNothing);
    expect(find.textContaining('자동 연결을 멈췄어요'), findsOneWidget);
    expect(launcher.opened, isEmpty);
  });

  testWidgets(
    'Only 켜기 is offered where this launcher cannot connect: no way to connect, or a PC not approved',
    (tester) async {
      final launcher = _Launcher(_off)..connects = false;
      await launcher.show(tester);
      await tester.tap(find.byKey(const Key('start-qa')));
      await launcher.settle(tester);
      expect(find.byKey(const Key('confirm-power-start-qa')), findsOneWidget);
      expect(find.byKey(const Key('confirm-power-connect-qa')), findsNothing);
      expect(find.text('켜진 뒤에 연결할 수 있어요.'), findsOneWidget);
      await tester.tap(find.byKey(const Key('cancel-power-start-qa')));
      await launcher.settle(tester);
      launcher.connects = true;
      for (final approved in [false, true]) {
        await launcher.show(tester, _pc(approved: approved));
        await tester.tap(find.byKey(const Key('desktop-power-qa')));
        await launcher.settle(tester);
        await tester.tap(find.byKey(const Key('power-start-qa')));
        await launcher.settle(tester);
        expect(find.text('로컬 PC를 켤까요?'), findsOneWidget);
        expect(
          find.byKey(const Key('confirm-power-connect-qa')),
          approved ? findsOneWidget : findsNothing,
          reason: 'approved: $approved',
        );
        await tester.tap(find.byKey(const Key('cancel-power-start-qa')));
        await launcher.settle(tester);
      }
      expect(launcher.asked, isEmpty);
    },
  );

  testWidgets(
    'A PC that wakes to its lock screen is connected to by itself (lock-stream-v1)',
    (tester) async {
      final launcher = _Launcher(_pc(approved: true));
      await launcher.show(tester);
      await tester.tap(find.byKey(const Key('desktop-power-qa')));
      await launcher.settle(tester);
      await tester.tap(find.byKey(const Key('power-start-qa')));
      await launcher.settle(tester);
      await tester.tap(find.byKey(const Key('confirm-power-connect-qa')));
      await launcher.settle(tester);
      expect(launcher.asked, ['qa start']);
      launcher.power.complete();
      await launcher.settle(tester);
      await launcher.seconds(tester, 20);
      expect(launcher.opened, isEmpty);
      await launcher.show(tester, _lockedPc);
      expect(launcher.opened, [SessionDisplayMode.windowed]);
      await launcher.show(tester);
      await launcher.seconds(tester, 3);
      expect(launcher.opened, hasLength(1));
      expect(find.text('Windows가 잠겨 있어요'), findsOneWidget);
    },
  );
}
