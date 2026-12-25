import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';

import 'package:multitap_client/app.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/desktop_mapping.dart';

import 'auth_flow_test.dart' show TestBroker;
import 'helpers/pump_work.dart';

// 절전하지 않기 (host-awake-v1) in the Windows client: parsing, the ⏻ row of
// a PC that is on, and what the person is told. The broker is a recording
// fixture; nothing here reaches a PC.
const pcId = 'pc-a1234567-89ab-cdef-8123-0123456789ab';

BrokerDesktop pc({bool online = true, bool? awake = false}) => BrokerDesktop(
  id: pcId,
  name: 'TOWER-PC',
  kind: 'pc',
  description: '',
  os: 'Windows',
  status: online ? 'ready' : 'host_offline',
  canConnect: false,
  localPcApproved: true,
  hostConnected: online,
  pcPower: PcPowerState(
    supported: true,
    actions: online ? const {'shutdown', 'reboot'} : const {'start'},
    wake: true,
    awake: awake,
  ),
);

class AwakeBroker extends TestBroker implements PcAwakeBrokerApi {
  final sent = <(String, bool)>[];
  BrokerException? refusal;
  Object? broken;
  Completer<bool>? answer;

  @override
  Future<bool> setPcAwake(String token, String desktopId, bool enabled) async {
    sent.add((desktopId, enabled));
    if (broken != null) throw broken!;
    if (refusal != null) throw refusal!;
    final held = await (answer?.future ?? Future.value(enabled));
    // The next list read says what the PC holds, as the broker's does.
    assigned = [pc(awake: held)];
    return held;
  }
}

void main() {
  test('awake is a true or a false, or no switch at all', () {
    Map<String, dynamic> json(Object? awake, {bool has = true}) => {
      'id': pcId,
      'name': 'TOWER-PC',
      'kind': 'pc',
      'description': '',
      'os': 'Windows',
      'status': 'ready',
      'canConnect': true,
      'localPcApproved': true,
      'host': {'connected': true},
      'pcPower': {
        'protocol': 'pc-power-v1',
        'actions': ['shutdown', 'reboot'],
        'wake': true,
        'wakeSender': 'server',
        'busy': false,
        if (has) 'awake': awake,
      },
    };
    expect(BrokerDesktop.fromJson(json(true)).pcPower.awake, isTrue);
    expect(BrokerDesktop.fromJson(json(false)).pcPower.awake, isFalse);
    for (final wrong in <Object?>[null, 1, 'true', <bool>[true]]) {
      final parsed = BrokerDesktop.fromJson(json(wrong)).pcPower;
      expect(parsed.awake, isNull, reason: '$wrong');
      expect(parsed.supported, isTrue, reason: 'The rest still stands.');
    }
    expect(BrokerDesktop.fromJson(json(null, has: false)).pcPower.awake, isNull);
    expect(PcPowerState.absent.awake, isNull);
    final changed = BrokerDesktop.fromJson(json(false)).pcPower.withAwake(true);
    expect(changed.awake, isTrue);
    expect(
      [changed.supported, changed.actions, changed.wake, changed.wakeSender],
      [
        true,
        {'shutdown', 'reboot'},
        true,
        'server',
      ],
    );
    final machine = machineFromBroker(pc(awake: false));
    final kept = machine.withPcPower(machine.pcPower.withAwake(true));
    expect(kept.pcPower.awake, isTrue);
    expect([kept.id, kept.name, kept.kind, kept.hostOnline], [
      machine.id,
      machine.name,
      machine.kind,
      machine.hostOnline,
    ]);
    expect(pcWakeRequirements.last, contains('절전하지 않기'));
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

  Future<void> openPower(WidgetTester tester) async {
    await tester.tap(find.byKey(const Key('desktop-power-$pcId')));
    await pumpWork(tester);
  }

  const row = Key('power-awake-$pcId'), note = Key('power-awake-$pcId-note');

  testWidgets(
    'A PC that is on has 절전하지 않기 in ⏻: pressing it asks the server, says what holds, and the row shows 켜짐',
    (tester) async {
      final api = AwakeBroker()..assigned = [pc()];
      await login(tester, api);
      await openPower(tester);
      expect(find.byKey(row), findsOneWidget);
      expect(find.text('절전하지 않기'), findsOneWidget);
      expect(find.byKey(note), findsNothing, reason: 'Off has no mark.');
      // It is the last row, apart from 종료 and 다시 시작.
      expect(
        tester.getTopLeft(find.byKey(row)).dy,
        greaterThan(
          tester.getTopLeft(find.byKey(const Key('power-reboot-$pcId'))).dy,
        ),
      );
      await tester.tap(find.byKey(row));
      await pumpWork(tester);
      expect(api.sent, [(pcId, true)]);
      expect(find.text('TOWER-PC: 스스로 절전하지 않아요.'), findsOneWidget);
      await openPower(tester);
      expect(find.byKey(note), findsOneWidget);
      expect(tester.widget<Text>(find.byKey(note)).data, '켜짐');
      await tester.tap(find.byKey(row));
      await pumpWork(tester);
      expect(api.sent, [(pcId, true), (pcId, false)]);
      expect(find.text('TOWER-PC: Windows 설정대로 절전해요.'), findsOneWidget);
      await openPower(tester);
      expect(find.byKey(note), findsNothing);
    },
  );

  testWidgets('While a change is being sent the row cannot be pressed twice', (
    tester,
  ) async {
    final api = AwakeBroker()
      ..assigned = [pc()]
      ..answer = Completer<bool>();
    await login(tester, api);
    await openPower(tester);
    await tester.tap(find.byKey(row));
    await tester.pump();
    await openPower(tester);
    await tester.tap(find.byKey(row), warnIfMissed: false);
    await tester.pump();
    expect(api.sent, [(pcId, true)]);
    api.answer!.complete(true);
    await pumpWork(tester);
    expect(find.text('TOWER-PC: 스스로 절전하지 않아요.'), findsOneWidget);
  });

  testWidgets(
    'A refusal says why in one line and the row stays as it was',
    (tester) async {
      final api = AwakeBroker()
        ..assigned = [pc()]
        ..refusal = const BrokerException('pc_awake_refused', 409);
      await login(tester, api);
      await openPower(tester);
      await tester.tap(find.byKey(row));
      await pumpWork(tester);
      expect(
        find.text('PC가 절전하지 않기를 바꾸지 못했어요. 잠시 뒤 다시 해 보세요.'),
        findsOneWidget,
      );
      const own = '절전하지 않기를 바꾸지 못했어요. PC가 켜져 있는지 확인하세요.';
      for (final (code, status) in [
        ('pc_awake_unavailable', 409),
        ('pc_awake_no_answer', 504),
      ]) {
        api.refusal = BrokerException(code, status);
        await openPower(tester);
        expect(find.byKey(note), findsNothing);
        await tester.tap(find.byKey(row));
        await pumpWork(tester);
        expect(find.text(own), findsOneWidget, reason: code);
      }
      // A reason that is the request's, not the PC's, keeps its own words:
      // "check that the PC is on" would send the person the wrong way.
      for (final refusal in const [
        BrokerException('too_many_power_attempts', 429),
        BrokerException('power_in_progress', 409),
        BrokerException('network_error', 0, 'timeout'),
      ]) {
        api.refusal = refusal;
        await openPower(tester);
        await tester.tap(find.byKey(row));
        await pumpWork(tester);
        expect(refusal.message, isNot(own), reason: refusal.code);
        expect(find.text(refusal.message), findsOneWidget, reason: refusal.code);
        expect(find.text(own), findsNothing, reason: refusal.code);
      }
      expect(
        const BrokerException('power_in_progress', 409).message,
        '전원 작업이 진행 중이에요. 끝난 뒤 다시 시도하세요.',
      );
      // Something that is no answer of the server at all.
      api.refusal = null;
      api.broken = StateError('fixture');
      await openPower(tester);
      await tester.tap(find.byKey(row));
      await pumpWork(tester);
      expect(find.text(own), findsOneWidget);
      api.broken = null;
      api.refusal = const BrokerException('desktop_not_found', 404);
      await openPower(tester);
      await tester.tap(find.byKey(row));
      await pumpWork(tester);
      expect(find.text('이 데스크톱은 더 이상 내게 배정돼 있지 않아요.'), findsOneWidget);
      expect(api.sent.length, 8);
      expect(api.sent.every((entry) => entry == (pcId, true)), isTrue);
    },
  );

  testWidgets('No row for a PC that is off', (tester) async {
    final off = AwakeBroker()..assigned = [pc(online: false, awake: null)];
    await login(tester, off);
    await openPower(tester);
    expect(find.byKey(const Key('power-start-$pcId')), findsOneWidget);
    expect(find.byKey(row), findsNothing);
  });

  testWidgets('No row for a Host that does not tell it', (tester) async {
    final old = AwakeBroker()..assigned = [pc(awake: null)];
    await login(tester, old);
    await openPower(tester);
    expect(find.byKey(const Key('power-reboot-$pcId')), findsOneWidget);
    expect(find.byKey(row), findsNothing);
  });

  testWidgets('No row from a server connection that cannot change it', (
    tester,
  ) async {
    final plain = TestBroker()..assigned = [pc()];
    await login(tester, plain);
    await openPower(tester);
    expect(find.byKey(const Key('power-reboot-$pcId')), findsOneWidget);
    expect(find.byKey(row), findsNothing);
  });

  test('The messages of the fixed codes', () {
    expect(
      const BrokerException('pc_awake_refused', 409).message,
      'PC가 절전하지 않기를 바꾸지 못했어요. 잠시 뒤 다시 해 보세요.',
    );
    for (final code in ['pc_awake_unavailable', 'pc_awake_no_answer']) {
      expect(
        BrokerException(code, 409).message,
        '절전하지 않기를 바꾸지 못했어요. PC가 켜져 있는지 확인하세요.',
      );
    }
  });
}
