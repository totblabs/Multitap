// The question before 다시 시작, 종료 and 정지, and before 'Console 끊고 연결',
// says whose connection ends: another person's stream or Console by name, or
// that it is one's own. From the server's list as it arrives; the Windows
// launcher and the remote window's card. Widget checks only.
import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/desktop_mapping.dart';
import 'package:multitap_client/l10n/l10n.dart';
import 'package:multitap_client/models/desktop_machine.dart';
import 'package:multitap_client/models/vm_resources.dart';
import 'package:multitap_client/ui/app_theme.dart';
import 'package:multitap_client/ui/remote_view.dart';
import 'package:multitap_client/ui/workspace_shell.dart';

import 'helpers/pump_work.dart';
import 'session_recovery_test.dart' show mockPresentation;

/// One running desktop as the server lists it, with [use] beside it.
Map<String, dynamic> listed(Map<String, dynamic> use) => {
  'id': 'pve-149',
  'name': 'TESTER',
  'kind': 'vm',
  'description': '',
  'os': 'Windows 11',
  'status': 'online',
  'canConnect': use['consoleInUse'] != true,
  'powerState': 'running',
  'powerCheckedAt': '2026-12-28T00:00:00.000Z',
  'powerStale': false,
  'powerCanForceStop': true,
  'host': {'connected': true},
  ...use,
};

/// What the server says of a desktop somebody uses, and what the question
/// makes of it in both languages.
const cutOffs = <(String, Map<String, dynamic>, String, String)>[
  (
    'another account\'s stream',
    {
      'activeSession': {'mine': false, 'account': 'hong.gildong'},
    },
    '사용 중인 hong.gildong 님의 연결이 끊겨요.',
    "hong.gildong's open connection will end.",
  ),
  (
    'a stream without a name (an older server)',
    {
      'activeSession': {'mine': false},
    },
    '다른 사용자의 연결이 끊겨요.',
    "Another user's open connection will end.",
  ),
  (
    'a connection of which only that is known (an older server)',
    {
      'hostUpdate': {'protocol': 'host-update-v1', 'sessionActive': true},
    },
    '지금 열려 있는 연결이 끊겨요.',
    'The open connection will end.',
  ),
  (
    'one\'s own stream',
    {
      'activeSession': {'mine': true},
    },
    '지금 열려 있는 내 연결이 끊겨요.',
    'Your own open connection will end.',
  ),
  (
    'another account\'s Console',
    {
      'consoleInUse': true,
      'activeConsole': {'mine': false, 'account': 'hong.gildong'},
    },
    'hong.gildong 님의 Console 연결이 끊겨요.',
    "hong.gildong's Console connection will end.",
  ),
  (
    'a Console without a name (an older server)',
    {'consoleInUse': true},
    '지금 열려 있는 Console 연결이 끊겨요.',
    'The open Console connection will end.',
  ),
  (
    'one\'s own Console',
    {
      'consoleInUse': true,
      'activeConsole': {'mine': true},
    },
    '지금 열려 있는 내 Console 연결이 끊겨요.',
    'Your own open Console connection will end.',
  ),
];

DesktopMachine _machine(Map<String, dynamic> use) =>
    machineFromBroker(BrokerDesktop.fromJson(listed(use)));

Future<List<String>> _show(WidgetTester t, DesktopMachine machine) async {
  t.view.devicePixelRatio = 1;
  t.view.physicalSize = const Size(1400, 1000);
  addTearDown(t.view.resetPhysicalSize);
  addTearDown(t.view.resetDevicePixelRatio);
  final asked = <String>[];
  await t.pumpWidget(
    MaterialApp(
      theme: buildAppTheme(),
      home: WorkspaceShell(
        // Another desktop each time: nothing of the last one stays.
        key: UniqueKey(),
        onSignOut: () {},
        onRefresh: () {},
        displayName: 'alice',
        serverOrigin: 'https://vdi.example.com',
        machines: [machine],
        onPower: (id, action) async => asked.add(action),
        onEndConsoles: (id) async => asked.add('end-console'),
      ),
    ),
  );
  await pumpWork(t);
  return asked;
}

/// Asks for [action] in the ⏻ menu.
Future<void> _ask(WidgetTester t, String action) async {
  await t.tap(find.byKey(const Key('desktop-power-pve-149')));
  await pumpWork(t);
  await t.tap(find.byKey(Key('power-$action-pve-149')));
  await pumpWork(t);
}

Future<void> _cancel(WidgetTester t, String action) async {
  await t.tap(find.byKey(Key('cancel-power-$action-pve-149')));
  await pumpWork(t);
}

void main() {
  for (final english in [false, true]) {
    testWidgets(
      'The question before a restart, a shutdown and a stop says whose connection ends, in ${english ? 'English' : 'Korean'}',
      (t) async {
        if (english) {
          // Back to Korean in the next test's setUp (flutter_test_config).
          AppLanguageController.debugSystemLanguage = 'en';
          AppLanguageController.instance.debugReset();
        }
        for (final (what, use, korean, inEnglish) in cutOffs) {
          final asked = await _show(t, _machine(use));
          for (final action in ['reboot', 'shutdown', 'stop']) {
            await _ask(t, action);
            expect(
              find.textContaining(english ? inEnglish : korean),
              findsOneWidget,
              reason: '$action over $what',
            );
            await _cancel(t, action);
          }
          expect(asked, isEmpty);
        }
      },
    );
  }

  testWidgets('A desktop nobody uses is asked about as before', (t) async {
    await _show(t, _machine(const {}));
    for (final (action, message) in [
      ('reboot', '저장하지 않은 작업이 있으면 먼저 저장하세요.'),
      ('shutdown', 'Windows를 정상적으로 끄도록 요청해요. 저장하지 않은 작업이 있으면 먼저 저장하세요.'),
      ('stop', '전원을 바로 끊어요. 저장하지 않은 작업이 사라질 수 있어요. Windows가 응답하지 않을 때만 쓰세요.'),
    ]) {
      await _ask(t, action);
      expect(find.text(message), findsOneWidget, reason: action);
      await _cancel(t, action);
    }
  });

  testWidgets(
    'The name stays with the desktop through every later reading of it, and is not on its card',
    (t) async {
      final machine = _machine(cutOffs[4].$2)
          .withDisplay(const VirtualDisplayState())
          .withResources(const VmResources())
          .withOrganize(DesktopOrganize.none)
          .withPcPower(PcPowerState.absent)
          .withHostUpdate(HostUpdateState.absent)
          .withPower(
            state: 'running',
            checkedAt: DateTime.utc(2026, 12, 28),
            stale: false,
            busy: false,
            canForceStop: true,
          );
      final asked = await _show(t, machine);
      expect(find.text('Console에서 사용 중이에요'), findsOneWidget);
      expect(find.textContaining('hong.gildong'), findsNothing);
      await _ask(t, 'reboot');
      expect(
        find.text('hong.gildong 님의 Console 연결이 끊겨요.\n저장하지 않은 작업이 있으면 먼저 저장하세요.'),
        findsOneWidget,
      );
      await t.tap(find.byKey(const Key('confirm-power-reboot-pve-149')));
      await pumpWork(t);
      expect(asked, ['reboot']);
    },
  );

  testWidgets("'Console 끊고 연결' says whose Console it ends", (t) async {
    for (final (what, use, korean, _) in cutOffs.skip(4)) {
      final asked = await _show(t, _machine(use));
      await t.tap(find.byKey(const Key('attention-pve-149')));
      await pumpWork(t);
      expect(find.text('Console을 끊고 연결할까요?'), findsOneWidget);
      expect(
        find.text('$korean\n데스크톱과 실행 중인 작업은 그대로예요.'),
        findsOneWidget,
        reason: what,
      );
      expect(asked, isEmpty);
      await t.tap(find.text('취소'));
      await pumpWork(t);
    }
  });

  testWidgets(
    'The remote window\'s card names the Console its button ends, where the server says whose it is',
    (t) async {
      for (final (what, use, korean, _) in cutOffs.skip(4)) {
        mockPresentation();
        await t.pumpWidget(
          MaterialApp(
            theme: buildAppTheme(),
            home: Scaffold(
              body: RemoteView(
                key: UniqueKey(),
                machine: _machine(const {}),
                load: () => fail('A Console holds the desktop.'),
                onEndConsoles: () async => fail('Nobody pressed it.'),
                onRefreshDesktop: () async => _machine(use),
              ),
            ),
          ),
        );
        await t.pumpAndSettle();
        expect(
          find.byKey(const Key('release-console-connection')),
          findsOneWidget,
        );
        expect(
          find.text('Console을 끊고 스트리밍으로 연결할 수 있어요.'),
          findsOneWidget,
        );
        // Without a name the headline has said it all.
        expect(
          find.text(korean),
          use.containsKey('activeConsole') ? findsOneWidget : findsNothing,
          reason: what,
        );
        await t.pumpWidget(const SizedBox.shrink());
      }
    },
  );
}
