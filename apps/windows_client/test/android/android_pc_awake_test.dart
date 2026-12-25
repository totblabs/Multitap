import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_app.dart';
import 'package:multitap_client/data/broker_api.dart';

import 'android_launcher_test.dart' show FakeBroker, MemoryStore;
import '../helpers/pump_work.dart';

// 절전하지 않기 (host-awake-v1) on Android: the ⏻ row of a PC that is on,
// against a recording broker.
const pcId = 'pc-a1234567-89ab-cdef-8123-0123456789ab';

BrokerDesktop _pc({bool online = true, bool? awake = false}) => BrokerDesktop(
  id: pcId,
  name: 'TOWER-PC',
  kind: 'pc',
  description: '',
  os: 'Windows',
  status: online ? 'ready' : 'host_offline',
  canConnect: online,
  canStream: online,
  localPcApproved: true,
  hostConnected: online,
  pcPower: PcPowerState(
    supported: true,
    actions: online ? const {'shutdown', 'reboot'} : const {'start'},
    wake: true,
    awake: awake,
  ),
);

class _AwakeBroker extends FakeBroker implements PcAwakeBrokerApi {
  _AwakeBroker(super.inventory);
  final sent = <(String, bool)>[];
  BrokerException? refusal;

  /// What the list says after an answer: null keeps the list as it was (a
  /// read that began before the change).
  bool listFollows = true;

  @override
  Future<bool> setPcAwake(String token, String desktopId, bool enabled) async {
    sent.add((desktopId, enabled));
    if (refusal != null) throw refusal!;
    if (listFollows) inventory = [_pc(awake: enabled)];
    return enabled;
  }
}

Future<void> _signIn(WidgetTester tester, FakeBroker broker) async {
  tester.view.physicalSize = const Size(1080, 9000);
  tester.view.devicePixelRatio = 3;
  addTearDown(tester.view.resetPhysicalSize);
  addTearDown(tester.view.resetDevicePixelRatio);
  final fixture = MemoryStore(origin: 'https://vdi.example', username: 'tester');
  fixture.prefs.putIfAbsent('launcher.view', () => 'cards');
  fixture.install();
  await tester.pumpWidget(AndroidVdiApp(apiFactory: (_) => broker));
  await pumpWork(tester);
  await tester.enterText(
    find.byKey(const Key('sign-in-password')),
    'secret-pass',
  );
  await _tapVisible(tester, find.byKey(const Key('login-submit')));
  await pumpWork(tester);
}

Future<void> _tapVisible(WidgetTester tester, Finder target) async {
  await tester.ensureVisible(target);
  await pumpWork(tester);
  await tester.tap(target);
}

Future<void> _openPower(WidgetTester tester) async {
  await _tapVisible(tester, find.byKey(const Key('desktop-power-$pcId')));
  await pumpWork(tester);
}

void main() {
  const row = Key('power-awake-$pcId'), note = Key('power-awake-$pcId-note');

  testWidgets(
    'A PC that is on has 절전하지 않기 in ⏻; the answer shows at once, also before the next list read',
    (tester) async {
      final broker = _AwakeBroker([_pc()])..listFollows = false;
      await _signIn(tester, broker);
      await _openPower(tester);
      expect(find.byKey(row), findsOneWidget);
      expect(find.byKey(note), findsNothing);
      // A finger-sized row, as the other power rows.
      expect(tester.getSize(find.byKey(row)).height, greaterThanOrEqualTo(48));
      await tester.tap(find.byKey(row));
      await pumpWork(tester);
      expect(broker.sent, [(pcId, true)]);
      expect(find.text('TOWER-PC: 스스로 절전하지 않아요.'), findsOneWidget);
      await _openPower(tester);
      expect(find.byKey(note), findsOneWidget, reason: 'The answer, not the old list.');
      await tester.tap(find.byKey(row));
      await pumpWork(tester);
      expect(broker.sent, [(pcId, true), (pcId, false)]);
      expect(find.text('TOWER-PC: Windows 설정대로 절전해요.'), findsOneWidget);
    },
  );

  testWidgets('A refusal says why and the row stays as it was', (tester) async {
    final broker = _AwakeBroker([_pc()])
      ..refusal = const BrokerException('pc_awake_refused', 409);
    await _signIn(tester, broker);
    await _openPower(tester);
    await tester.tap(find.byKey(row));
    await pumpWork(tester);
    expect(find.text('PC가 절전하지 않기를 바꾸지 못했어요. 잠시 뒤 다시 해 보세요.'), findsOneWidget);
    const own = '절전하지 않기를 바꾸지 못했어요. PC가 켜져 있는지 확인하세요.';
    broker.refusal = const BrokerException('pc_awake_no_answer', 504);
    await _openPower(tester);
    expect(find.byKey(note), findsNothing);
    await tester.tap(find.byKey(row));
    await pumpWork(tester);
    expect(find.text(own), findsOneWidget);
    // A reason that is the request's keeps its own words.
    const busy = BrokerException('power_in_progress', 409);
    broker.refusal = busy;
    await _openPower(tester);
    await tester.tap(find.byKey(row));
    await pumpWork(tester);
    expect(find.text(busy.message), findsOneWidget);
    expect(find.text(own), findsNothing);
  });

  testWidgets('No row for a PC that is off', (tester) async {
    final broker = _AwakeBroker([_pc(online: false, awake: null)]);
    await _signIn(tester, broker);
    await _openPower(tester);
    expect(find.byKey(const Key('power-start-$pcId')), findsOneWidget);
    expect(find.byKey(row), findsNothing);
  });

  testWidgets('No row for a Host that does not tell it', (tester) async {
    final broker = _AwakeBroker([_pc(awake: null)]);
    await _signIn(tester, broker);
    await _openPower(tester);
    expect(find.byKey(const Key('power-reboot-$pcId')), findsOneWidget);
    expect(find.byKey(row), findsNothing);
  });

  testWidgets('No row from a server connection that cannot change it', (
    tester,
  ) async {
    final broker = FakeBroker([_pc()]);
    await _signIn(tester, broker);
    await _openPower(tester);
    expect(find.byKey(const Key('power-reboot-$pcId')), findsOneWidget);
    expect(find.byKey(row), findsNothing);
  });
}
