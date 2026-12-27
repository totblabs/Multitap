// 종료 and 다시 시작 of a local PC on the phone, whose Windows takes them and
// carries out neither. The real AndroidVdiApp over a fake server.
import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_app.dart';

import 'android_launcher_test.dart' show FakeBroker, MemoryStore;
import '../helpers/hanging_pc.dart';
import '../helpers/pump_work.dart';

class _Broker extends FakeBroker with HangingPc {
  _Broker() : super([]);
}

void main() {
  testWidgets(
    'A 종료 can be asked over a 다시 시작 that hangs; one the PC does not carry out either says so on the card',
    (tester) async {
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
      await tester.enterText(
        find.byKey(const Key('sign-in-password')),
        'synthetic',
      );
      final login = find.byKey(const Key('login-submit'));
      await tester.ensureVisible(login);
      await tester.tap(login);
      await pumpWork(tester);
      await shutDownOverHangingRestart(tester, broker);
    },
  );
}
