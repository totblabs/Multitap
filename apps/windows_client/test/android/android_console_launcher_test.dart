// Public launcher/console intent ownership against a fake broker.
// No Proxmox, network connection or actual credentials.
import 'dart:async';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_app.dart';
import 'package:multitap_client/android/android_remote.dart';
import 'package:multitap_client/android/android_session_keepalive.dart';
import 'package:multitap_client/android/android_store.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/models/stream_options.dart' show RemoteMonitor;
import 'package:multitap_client/models/stream_preparation.dart';

import 'android_launcher_test.dart' show FakeBroker, MemoryStore, mainButton;

BrokerDesktop desktop({
  String id = 'pve-149',
  String kind = 'vm',
  String? browserProtocol = 'console-browser-v1',
  bool hostConnected = false,
  bool consoleInUse = false,
  VirtualDisplayState display = const VirtualDisplayState(),
}) => BrokerDesktop(
  id: id,
  name: 'Fixture $id',
  kind: kind,
  description: '',
  os: 'Windows',
  status: 'host_offline',
  canConnect: false,
  canStream: false,
  hostConnected: hostConnected,
  consoleInUse: consoleInUse,
  display: display,
  powerCanForceStop: true,
  consoleBrowserProtocol: browserProtocol,
  consoleWebViewProtocol: browserProtocol == 'console-browser-v1'
      ? 'console-webview-v1'
      : null,
  power: const BrokerPowerSnapshot(state: 'running', stale: false),
);

const pcId = 'pc-a1234567-89ab-cdef-8123-0123456789ab';

/// A connected local PC, locked unless [state] says otherwise. The broker
/// names the Console page for it ([offered]) only while it is locked.
BrokerDesktop localPc({
  bool offered = true,
  bool consoleInUse = false,
  StreamPreparation? state = StreamPreparation.locked,
}) => BrokerDesktop(
  id: pcId,
  name: 'TOWER-PC',
  kind: 'pc',
  description: '',
  os: 'Windows',
  status: 'ready',
  canConnect: state == null && !consoleInUse,
  canStream: state == null && !consoleInUse,
  hostConnected: true,
  interactiveSession: state == null,
  localPcApproved: true,
  streamPreparation: state,
  consoleInUse: consoleInUse,
  consoleWebViewProtocol: offered ? 'console-webview-v1' : null,
  virtualDisplayReady: state == null,
  display: VirtualDisplayState(
    supported: true,
    activeCount: state == null ? 1 : 0,
    stale: false,
    checkedAt: DateTime.utc(2026, 12, 31),
  ),
  monitors: [
    if (state == null) const RemoteMonitor(id: '0', width: 1920, height: 1080),
  ],
  pcPower: const PcPowerState(
    supported: true,
    actions: {'shutdown', 'reboot'},
    wake: true,
  ),
);

class ConsoleBroker extends FakeBroker
    implements ConsoleWebViewBrokerApi, ConsoleTakeoverBrokerApi {
  ConsoleBroker(super.inventory);
  Completer<List<BrokerDesktop>>? nextRead;
  @override
  Future<BrokerConsoleWebViewGrant> createConsoleWebView(
    String token,
    String desktopId,
  ) async => BrokerConsoleWebViewGrant(
    path: '/console/$desktopId/attach',
    code: 'c' * 43,
    expiresAt: DateTime.now().add(const Duration(seconds: 30)),
  );
  @override
  Future<void> closeConsoleWebViews(
    String token,
    String desktopId, {
    String? ownerId,
  }) async {}
  @override
  Future<int> endConsoles(String token, String desktopId) async {
    calls.add('endConsoles:$desktopId');
    return 1;
  }

  @override
  Future<List<BrokerDesktop>> desktops(String token) {
    final pending = nextRead;
    if (pending == null) return super.desktops(token);
    nextRead = null;
    calls.add('desktops');
    return pending.future;
  }
}

Future<void> bounded(WidgetTester t) async {
  for (var frame = 0; frame < 10; frame++) {
    await t.pump(const Duration(milliseconds: 40));
  }
}

Future<void> tap(WidgetTester t, String key) async {
  final target = find.byKey(Key(key));
  await t.ensureVisible(target);
  await t.pump();
  expect(target.hitTestable(), findsOneWidget, reason: key);
  await t.tap(target);
  await bounded(t);
}

Future<void> boot(
  WidgetTester t,
  FakeBroker broker, {
  String origin = 'https://fixture.invalid',
  Key? key,
}) async {
  t.view.physicalSize = const Size(390, 844);
  t.view.devicePixelRatio = 1;
  addTearDown(t.view.reset);
  MemoryStore(origin: origin, username: 'tester').install();
  if (Uri.parse(origin).scheme == 'http') {
    TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
        .setMockMethodCallHandler(
          AndroidStore.channel,
          (call) async => switch (call.method) {
            'transportSettings' => {
              'version': 2,
              'serverOrigin': origin,
              'httpConsentOrigin': origin,
            },
            'login' => {'username': 'tester', 'password': null},
            'preferences' => <String, String>{},
            'appVersion' => 'fixture',
            _ => null,
          },
        );
  }
  await t.pumpWidget(
    AndroidVdiApp(key: key, apiFactory: (_) => broker),
  );
  await t.pumpAndSettle();
  await t.enterText(find.byKey(const Key('sign-in-password')), 'fixture-only');
  await tap(t, 'login-submit');
}

/// ▾ beside the main button holds 긴급 콘솔, as on Windows; a
/// tile with no console to offer may have no ▾ at all.
Future<void> menu(WidgetTester t, [String id = 'pve-149']) async {
  if (find.byKey(Key('stream-modes-$id')).evaluate().isEmpty) return;
  await tap(t, 'stream-modes-$id');
}

Future<void> request(WidgetTester t, [String id = 'pve-149']) async {
  await menu(t, id);
  await tap(t, 'emergency-console-$id');
  expect(
    find.byKey(const Key('console-connect-confirm-dialog')),
    findsOneWidget,
  );
}

Future<void> finish(WidgetTester t) async {
  await t.pumpWidget(const SizedBox.shrink());
  await t.pump(const Duration(seconds: 1));
  expect(t.takeException(), isNull);
}

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  final browserCalls = <Map>[];
  var browserAvailable = true;
  setUp(() {
    browserCalls.clear();
    browserAvailable = true;
    TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
        .setMockMethodCallHandler(
          const MethodChannel('multitap/android/application'),
          (call) async {
            if (call.method != 'openConsoleWebView') return null;
            browserCalls.add(call.arguments as Map);
            return browserAvailable;
          },
        );
    TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger
        .setMockMethodCallHandler(
          AndroidSessionKeepalive.channel,
          (call) async => call.method == 'start' ? 'started' : true,
        );
  });
  tearDown(() {
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(AndroidStore.channel, null);
    messenger.setMockMethodCallHandler(AndroidSessionKeepalive.channel, null);
    messenger.setMockMethodCallHandler(
      const MethodChannel('multitap/android/application'),
      null,
    );
  });

  testWidgets(
    'the main button and the menu of a locked PC open its Console after one question',
    (t) async {
      final broker = ConsoleBroker([localPc()]);
      await boot(t, broker);
      expect(find.text('Windows가 잠겨 있어요'), findsOneWidget);
      expect(find.text('Console에서 잠금을 해제하세요.'), findsOneWidget);
      expect(
        find.descendant(
          of: mainButton(pcId),
          matching: find.text('Console로 열기'),
        ),
        findsOneWidget,
      );
      await t.tap(mainButton(pcId));
      await bounded(t);
      expect(
        find.textContaining(
          'Windows 잠금 화면을 열어요.\n잠금을 해제하면 연결할 수 있어요.',
        ),
        findsOneWidget,
      );
      expect(find.textContaining('Proxmox'), findsNothing);
      await tap(t, 'cancel-console-connect');
      expect(browserCalls, isEmpty);
      await request(t, pcId);
      await tap(t, 'confirm-console-$pcId');
      expect(browserCalls, [
        {
          'origin': 'https://fixture.invalid',
          'desktopId': pcId,
          'attachPath': '/console/$pcId/attach',
          'code': 'c' * 43,
        },
      ]);
      expect(broker.calls.contains('connect'), isFalse);
      // The ordinary restart, which asks by force once Windows refuses it,
      // stays where it was.
      await tap(t, 'desktop-power-$pcId');
      expect(
        t
            .widget<MenuItemButton>(find.byKey(const Key('power-reboot-$pcId')))
            .onPressed,
        isNotNull,
      );
      await finish(t);
    },
  );

  for (final (name, pc) in [
    ('locked, an older server', localPc(offered: false)),
    ('signed out', localPc(state: StreamPreparation.login)),
  ]) {
    testWidgets('a PC without a Console keeps 새로고침: $name', (t) async {
      final broker = ConsoleBroker([pc]);
      await boot(t, broker);
      expect(
        find.descendant(of: mainButton(pcId), matching: find.text('새로고침')),
        findsOneWidget,
      );
      expect(find.byKey(const Key('stream-modes-$pcId')), findsNothing);
      expect(find.textContaining('Console'), findsNothing);
      final reads = broker.calls.where((call) => call == 'desktops').length;
      await t.tap(mainButton(pcId));
      await bounded(t);
      expect(
        broker.calls.where((call) => call == 'desktops').length,
        greaterThan(reads),
      );
      expect(browserCalls, isEmpty);
      await finish(t);
    });
  }

  testWidgets(
    'a PC unlocked while the question is open says so and opens nothing',
    (t) async {
      final broker = ConsoleBroker([localPc()]);
      await boot(t, broker);
      await request(t, pcId);
      broker.inventory = [localPc(offered: false, state: null)];
      await tap(t, 'confirm-console-$pcId');
      expect(browserCalls, isEmpty);
      expect(find.textContaining('지금은 Console을 열 수 없어요.'), findsOneWidget);
      expect(broker.calls.contains('connect'), isFalse);
      await finish(t);
    },
  );

  testWidgets(
    'Console 끊고 연결 on a PC ends its Console, then connects once Windows takes a stream',
    (t) async {
      // The session's screen asks for the pen: answered here, or its limit of
      // two seconds outlives the test.
      const pen = MethodChannel('multitap/pen-input');
      t.binding.defaultBinaryMessenger.setMockMethodCallHandler(
        pen,
        (call) async => null,
      );
      addTearDown(
        () => t.binding.defaultBinaryMessenger.setMockMethodCallHandler(
          pen,
          null,
        ),
      );
      final broker = ConsoleBroker([localPc(consoleInUse: true)]);
      await boot(t, broker);
      expect(find.text('Console에서 사용 중이에요'), findsOneWidget);
      await t.tap(mainButton(pcId));
      await bounded(t);
      broker.inventory = [localPc(offered: false, state: null)];
      await tap(t, 'confirm-end-console-$pcId');
      for (var n = 0; n < 5 && !broker.calls.contains('connect'); n++) {
        await t.pump(const Duration(seconds: 1));
        await bounded(t);
      }
      expect(broker.calls, contains('endConsoles:$pcId'));
      expect(
        broker.calls.indexOf('endConsoles:$pcId'),
        lessThan(broker.calls.indexOf('connect')),
      );
      await finish(t);
    },
  );

  testWidgets(
    'physical PCs have no console entry even with console capabilities',
    (t) async {
      for (final broker in <FakeBroker>[
        ConsoleBroker([desktop(kind: 'pc')]),
      ]) {
        await boot(t, broker);
        await menu(t);
        expect(
          find.byKey(const Key('emergency-console-pve-149')),
          findsNothing,
        );
        expect(broker.calls.contains('connect'), isFalse);
        await finish(t);
      }
    },
  );

  for (final marker in <String?>[null, 'future']) {
    testWidgets(
      'a server without the WebView console marker ($marker) offers update guidance only',
      (t) async {
        final broker = ConsoleBroker([desktop(browserProtocol: marker)]);
        await boot(t, broker);
        await request(t);
        await tap(t, 'confirm-console-pve-149');
        expect(find.textContaining('Console을 열 수 없어요'), findsOneWidget);
        expect(browserCalls, isEmpty);
        await finish(t);
      },
    );
  }

  testWidgets('HTTP console explains HTTPS', (t) async {
    final broker = ConsoleBroker([desktop()]);
    await boot(t, broker, origin: 'http://fixture.invalid');
    await menu(t);
    await tap(t, 'emergency-console-pve-149');
    expect(find.textContaining('HTTPS 주소로 다시 로그인'), findsOneWidget);
    expect(browserCalls, isEmpty);
    await finish(t);
  });

  testWidgets(
    'Host-offline running VM offers a console but cancel opens nothing',
    (t) async {
      final broker = ConsoleBroker([desktop()]);
      await boot(t, broker);
      expect(find.byType(AndroidRemoteView), findsNothing);
      await request(t);
      await tap(t, 'cancel-console-connect');
      expect(browserCalls, isEmpty);
      expect(broker.calls.contains('connect'), isFalse);
      await finish(t);
    },
  );

  testWidgets(
    'beside an open Console the power is there to press, and 긴급 콘솔 too: its page says whose it is',
    (t) async {
      // The broker's word on the display while a Console holds it ([changing]
      // null), and while one opens or closes.
      BrokerDesktop held(String? changing) => desktop(
        hostConnected: true,
        consoleInUse: true,
        display: VirtualDisplayState.fromJson({
          'supported': false,
          'activeCount': null,
          'checkedAt': '2026-12-27T03:00:00.000Z',
          'stale': true,
          'busy': true,
          'changing': changing,
          'operation': null,
          'error': null,
        }),
      );
      bool enabled(String key) =>
          t.widget<MenuItemButton>(find.byKey(Key(key))).onPressed != null;
      final broker = ConsoleBroker([held('console')]);
      await boot(t, broker);
      await tap(t, 'desktop-power-pve-149');
      for (final action in ['reboot', 'shutdown', 'stop']) {
        expect(enabled('power-$action-pve-149'), isFalse, reason: action);
        expect(
          t
              .widget<Text>(find.byKey(Key('power-$action-pve-149-reason')))
              .data,
          'Console을 열거나 닫는 중이에요.\n끝나면 전원을 쓸 수 있어요.',
          reason: action,
        );
      }
      await finish(t);

      final open = ConsoleBroker([held(null)]);
      await boot(t, open);
      expect(find.text('Console에서 사용 중이에요'), findsOneWidget);
      await tap(t, 'desktop-power-pve-149');
      for (final action in ['reboot', 'shutdown', 'stop']) {
        expect(enabled('power-$action-pve-149'), isTrue, reason: action);
      }
      await tap(t, 'power-reboot-pve-149');
      await tap(t, 'confirm-power-reboot-pve-149');
      expect(open.calls, contains('power:reboot'));
      await request(t);
      await tap(t, 'confirm-console-pve-149');
      expect(browserCalls, hasLength(1));
      await finish(t);
    },
  );

  for (final removedAssignment in [true, false]) {
    testWidgets(
      'fresh read rejects ${removedAssignment ? 'removed assignment' : 'revoked capability'} before opening',
      (t) async {
        final broker = ConsoleBroker([desktop()]);
        await boot(t, broker);
        await request(t);
        broker.inventory = removedAssignment
            ? []
            : [desktop(browserProtocol: null)];
        final reads = broker.calls.where((call) => call == 'desktops').length;
        await tap(t, 'confirm-console-pve-149');
        expect(
          broker.calls.where((call) => call == 'desktops').length,
          greaterThan(reads),
        );
        expect(browserCalls, isEmpty);
        if (!removedAssignment) {
          expect(find.textContaining('Console을 열 수 없어요'), findsOneWidget);
        }
        expect(broker.calls.contains('connect'), isFalse);
        await finish(t);
      },
    );
  }

  testWidgets(
    'confirmed opens use only tokenless browser launch and preserve the launcher',
    (t) async {
      final broker = ConsoleBroker([desktop(), desktop(id: 'pve-150')]);
      await boot(t, broker);
      for (final id in ['pve-149', 'pve-149', 'pve-150']) {
        final before = browserCalls.length;
        await request(t, id);
        expect(browserCalls, hasLength(before));
        await tap(t, 'confirm-console-$id');
        expect(browserCalls, hasLength(before + 1));
        expect(browserCalls.last, {
          'origin': 'https://fixture.invalid',
          'desktopId': id,
          'attachPath': '/console/$id/attach',
          'code': 'c' * 43,
        });
        expect(find.byType(AndroidRemoteView), findsNothing);
        expect(find.text('내 데스크톱'), findsOneWidget);
      }
      expect(browserCalls, hasLength(3));
      expect(broker.calls.contains('connect'), isFalse);
      await finish(t);
    },
  );

  testWidgets(
    'a late fresh inventory after sign-out and another login cannot open an old-account console',
    (t) async {
      final broker = ConsoleBroker([desktop()]);
      await boot(t, broker);
      await request(t);
      final gate = Completer<List<BrokerDesktop>>();
      broker.nextRead = gate;
      await tap(t, 'confirm-console-pve-149');
      expect(browserCalls, isEmpty);
      await tap(t, 'account-menu');
      await tap(t, 'sign-out');
      await tap(t, 'confirm-sign-out');
      await t.enterText(find.byKey(const Key('sign-in-id')), 'another-account');
      await t.enterText(
        find.byKey(const Key('sign-in-password')),
        'fixture-only',
      );
      await tap(t, 'login-submit');
      gate.complete([desktop()]);
      await bounded(t);
      expect(broker.calls, contains('login:another-account'));
      expect(browserCalls, isEmpty);
      await finish(t);
    },
  );

  testWidgets(
    'replacing the server scope while a fresh read is pending cannot open either server console',
    (t) async {
      final old = ConsoleBroker([desktop()]);
      final current = ConsoleBroker([desktop()]);
      await boot(t, old, key: const ValueKey('old-server'));
      await request(t);
      final gate = Completer<List<BrokerDesktop>>();
      old.nextRead = gate;
      await tap(t, 'confirm-console-pve-149');
      await boot(
        t,
        current,
        origin: 'https://other.invalid',
        key: const ValueKey('current-server'),
      );
      gate.complete([desktop()]);
      await bounded(t);
      expect(browserCalls, isEmpty);
      expect(find.text('내 데스크톱'), findsOneWidget);
      await finish(t);
    },
  );

  testWidgets(
    'fresh-read permission failure opens nothing and makes no streaming request',
    (t) async {
      final broker = ConsoleBroker([desktop()]);
      await boot(t, broker);
      await request(t);
      final gate = Completer<List<BrokerDesktop>>();
      broker.nextRead = gate;
      await tap(t, 'confirm-console-pve-149');
      gate.completeError(
        const BrokerException('console_permission_denied', 403),
      );
      await bounded(t);
      expect(browserCalls, isEmpty);
      expect(broker.calls.contains('connect'), isFalse);
      await finish(t);
    },
  );

  testWidgets(
    'browser failure remains actionable',
    (t) async {
      browserAvailable = false;
      final broker = ConsoleBroker([desktop()]);
      await boot(t, broker);
      await request(t);
      await tap(t, 'confirm-console-pve-149');
      expect(browserCalls, hasLength(1));
      expect(find.textContaining('네트워크를 확인하고 다시 시도'), findsOneWidget);
      expect(broker.calls.contains('connect'), isFalse);
      await finish(t);
    },
  );
}
