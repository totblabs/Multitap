// 종료 and 다시 시작 of a local PC on the phone, whose Windows takes them and
// carries out neither, or refuses them because it is locked. The real
// AndroidVdiApp over a fake server.
import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_app.dart';
import 'package:multitap_client/data/broker_api.dart';

import 'android_launcher_test.dart' show FakeBroker, MemoryStore;
import '../helpers/hanging_pc.dart';
import '../helpers/pump_work.dart';

class _Broker extends FakeBroker with HangingPc implements ForcedPowerApi {
  _Broker() : super([]);

  /// The places in [tasks] that came by force (pc-power-force-v1).
  final forced = <int>[];
  @override
  Future<BrokerPowerResult> requestForcedPower(
    String token,
    String desktopId,
    String action,
  ) {
    forced.add(tasks.length);
    return requestPower(token, desktopId, action);
  }
}

Future<_Broker> _signedIn(WidgetTester tester) async {
  tester.view.physicalSize = const Size(1080, 2400);
  tester.view.devicePixelRatio = 3;
  addTearDown(tester.view.reset);
  MemoryStore(
    origin: 'https://vdi.example',
    username: 'tester',
    prefs: {'launcher.view': 'cards'},
  ).install();
  final broker = _Broker();
  await tester.pumpWidget(AndroidVdiApp(apiFactory: (_) => broker));
  await pumpWork(tester);
  await tester.enterText(find.byKey(const Key('sign-in-password')), 'synthetic');
  final login = find.byKey(const Key('login-submit'));
  await tester.ensureVisible(login);
  await tester.tap(login);
  await pumpWork(tester);
  return broker;
}

void main() {
  testWidgets(
    'A 종료 can be asked over a 다시 시작 that hangs; one the PC does not carry out either says so on the card',
    (tester) async {
      final broker = await _signedIn(tester);
      await shutDownOverHangingRestart(tester, broker);
    },
  );

  testWidgets(
    '종료 of a PC that nobody could start again says so, by the list as it is by then',
    (tester) async {
      final broker = await _signedIn(tester);
      Future<void> ask() async {
        await tester.tap(find.byKey(const Key('desktop-power-$hangingPcId')));
        await pumpWork(tester);
        await tester.tap(find.byKey(const Key('power-shutdown-$hangingPcId')));
        await pumpWork(tester);
      }

      final warning = find.textContaining('지금 끄면 앱에서는 다시 켤 수 없어요.');
      await ask();
      expect(warning, findsNothing);
      // The only other PC of its network is shut down while this is answered.
      broker.wakeSender = 'none';
      await tester.tap(
        find.byKey(const Key('confirm-power-shutdown-$hangingPcId')),
      );
      await tester.pump();
      broker.tell(0, 'stopped', 'machine_locked', true);
      await tester.pump(const Duration(seconds: 1));
      await pumpWork(tester);
      expect(
        find.byKey(const Key('confirm-force-shutdown-$hangingPcId')),
        findsOneWidget,
      );
      expect(warning, findsOneWidget);
      await tester.tap(
        find.byKey(const Key('cancel-force-shutdown-$hangingPcId')),
      );
      await tester.pump(const Duration(seconds: 1));
      await pumpWork(tester);
      await ask();
      expect(warning, findsOneWidget);
      expect(broker.forced, isEmpty);
    },
  );

  for (final action in ['reboot', 'shutdown']) {
    testWidgets(
      'A locked PC asks once more before it is ended by force: $action',
      (tester) async {
        final broker = await _signedIn(tester);
        Future<void> press() async {
          await tester.tap(
            find.byKey(const Key('desktop-power-$hangingPcId')),
          );
          await pumpWork(tester);
          await tester.tap(find.byKey(Key('power-$action-$hangingPcId')));
          await pumpWork(tester);
          await tester.tap(
            find.byKey(Key('confirm-power-$action-$hangingPcId')),
          );
          await tester.pump();
        }

        Future<void> polled() async {
          await tester.pump(const Duration(seconds: 1));
          await pumpWork(tester);
        }

        final ask = Key('confirm-force-$action-$hangingPcId');
        await press();
        broker.tell(0, 'stopped', 'machine_locked', true);
        await polled();
        expect(find.byKey(ask), findsOneWidget);
        expect(find.textContaining('저장하지 않은 작업은 사라져요'), findsOneWidget);
        // 취소: nothing more is sent, and nothing is said.
        await tester.tap(find.byKey(Key('cancel-force-$action-$hangingPcId')));
        await polled();
        expect([broker.asked, broker.forced], [
          [action],
          <int>[],
        ]);
        expect(find.byType(SnackBar), findsNothing);
        await press();
        broker.tell(1, 'stopped', 'machine_locked', true);
        await polled();
        await tester.tap(find.byKey(ask));
        await tester.pump();
        expect([broker.asked, broker.forced], [
          [action, action, action],
          [2],
        ]);
        broker.tell(2, 'stopped', 'OK');
        await polled();
        expect(find.byType(SnackBar), findsNothing);
        // A server or a Host that cannot: the reason, as before.
        await press();
        broker.tell(3, 'stopped', 'machine_locked');
        await polled();
        expect(find.byKey(ask), findsNothing);
        expect(find.textContaining('잠겨 있어 Windows가'), findsOneWidget);
        expect(broker.forced, [2]);
      },
    );
  }
}
