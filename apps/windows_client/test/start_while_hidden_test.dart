// 켜고 연결 while the launcher is minimised or in the tray: the real app and
// launcher with an in-memory broker and a stand-in for the runner's windows.
import 'package:flutter/foundation.dart';
import 'package:flutter/material.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/app.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/launcher_memory.dart';
import 'package:multitap_client/data/session_windows.dart';

import 'auth_flow_test.dart' show TestLoginMemory, fixtureOrigin;
import 'pc_login_replacement_lifetime_test.dart' show NativePolicyBroker;
import 'session_renewal_test.dart' show VirtualClock;
import 'workspace_live_state_test.dart' show LiveUpdates;

BrokerDesktop _desktop(String vmState) => BrokerDesktop(
  id: 'qa-vm',
  name: 'TESTER',
  kind: 'vm',
  description: '',
  os: 'Windows',
  status: vmState == 'ready' ? 'ready' : 'host_offline',
  canConnect: vmState == 'ready',
  canStream: vmState == 'ready',
  hostConnected: vmState == 'ready',
  interactiveSession: vmState == 'ready',
  virtualDisplayReady: vmState == 'ready',
  vmState: vmState,
  power: BrokerPowerSnapshot(
    state: vmState == 'off' ? 'stopped' : 'running',
    stale: false,
  ),
);

class _PoweringBroker extends NativePolicyBroker {
  _PoweringBroker(super.clock);
  var state = 'off';
  int reads = 0;
  final asked = <String>[];
  @override
  Future<List<BrokerDesktop>> desktops(String token) async {
    reads++;
    return [_desktop(state)];
  }

  @override
  Future<BrokerPowerResult> requestPower(
    String token,
    String desktopId,
    String action,
  ) async {
    asked.add(action);
    state = 'windows_starting';
    return BrokerPowerResult(
      power: const BrokerPowerSnapshot(state: 'running', stale: false),
      task: BrokerPowerTask(
        id: '12345678-1234-1234-1234-123456789012',
        desktopId: desktopId,
        action: action,
        status: 'stopped',
        exitStatus: 'OK',
      ),
    );
  }
}

void main() {
  final messenger =
      TestWidgetsFlutterBinding.ensureInitialized().defaultBinaryMessenger;
  setUp(() => debugDefaultTargetPlatformOverride = TargetPlatform.windows);
  tearDown(() {
    messenger.setMockMethodCallHandler(SessionWindows.channel, null);
    debugDefaultTargetPlatformOverride = null;
  });

  void state(WidgetTester t, AppLifecycleState state) =>
      t.binding.handleAppLifecycleStateChanged(state);

  /// The list, its live channel and the runner of one signed-in launcher.
  Future<(_PoweringBroker, List<LiveUpdates>, List<Map>)> launcher(
    WidgetTester t,
  ) async {
    t.view.physicalSize = const Size(1440, 900);
    t.view.devicePixelRatio = 1;
    addTearDown(t.view.reset);
    final clock = VirtualClock(), opens = <Map>[], watches = <LiveUpdates>[];
    final api = _PoweringBroker(clock);
    messenger.setMockMethodCallHandler(SessionWindows.channel, (call) async {
      if (call.method != 'open') return null;
      opens.add(call.arguments as Map);
      return {'opened': true};
    });
    final memory = SessionLauncherMemory();
    await memory.save(
      fixtureOrigin.toString(),
      const LauncherPreferences(showPreviews: false),
    );
    await t.pumpWidget(
      MultitapApp(
        api: api,
        serverOrigin: fixtureOrigin,
        clock: clock.call,
        loginMemory: TestLoginMemory(),
        launcherMemory: memory,
        desktopWatchFactory: (_, _) {
          watches.add(LiveUpdates());
          return watches.last;
        },
      ),
    );
    await t.pumpAndSettle();
    await t.enterText(find.byKey(const Key('sign-in-id')), 'fixture-user');
    await t.enterText(find.byKey(const Key('sign-in-password')), 'password');
    await t.tap(find.byKey(const Key('login-submit')));
    await t.pumpAndSettle();
    watches.last.ready();
    await t.pump();
    await t.pump();
    return (api, watches, opens);
  }

  Future<void> start(WidgetTester t, String answer) async {
    await t.tap(find.byKey(const Key('start-qa-vm')));
    await t.pump();
    await t.pump(const Duration(milliseconds: 300));
    await t.tap(find.byKey(Key('$answer-qa-vm')));
    for (var i = 0; i < 4; i++) {
      await t.pump(const Duration(milliseconds: 300));
    }
  }

  void hide(WidgetTester t) {
    state(t, AppLifecycleState.inactive);
    state(t, AppLifecycleState.hidden);
  }

  Future<void> finish(WidgetTester t) async {
    state(t, AppLifecycleState.inactive);
    state(t, AppLifecycleState.resumed);
    await t.pumpWidget(const SizedBox.shrink());
    await t.pumpAndSettle();
    debugDefaultTargetPlatformOverride = null;
  }

  testWidgets(
    'A launcher that was minimised or put in the tray opens the desktop when it is ready',
    (t) async {
      final (api, watches, opens) = await launcher(t);
      await start(t, 'confirm-power-connect');
      expect(api.asked, ['start']);
      expect(find.byKey(const Key('cancel-start-qa-vm')), findsOneWidget);
      hide(t);
      for (var i = 0; i < 40; i++) {
        await t.pump(const Duration(seconds: 1));
      }
      expect(opens, isEmpty);
      expect(watches.last.closed, isFalse, reason: 'the desktop is waited for');
      api.state = 'ready';
      watches.last.changed();
      for (var i = 0; i < 3; i++) {
        await t.pump(const Duration(seconds: 1));
      }
      expect(opens, hasLength(1));
      // Nothing is waited for any more: a hidden launcher is quiet again.
      await t.pump(const Duration(seconds: 1));
      expect(watches.last.closed, isTrue);
      final reads = api.reads;
      for (var i = 0; i < 30; i++) {
        await t.pump(const Duration(seconds: 1));
      }
      expect(api.reads, reads);
      expect(opens, hasLength(1));
      await finish(t);
    },
  );

  testWidgets('The same without the live channel: the list is read in time', (
    t,
  ) async {
    final (api, watches, opens) = await launcher(t);
    await start(t, 'confirm-power-connect');
    hide(t);
    watches.last.connected = false;
    api.state = 'ready';
    for (var i = 0; i < 15; i++) {
      await t.pump(const Duration(seconds: 1));
    }
    expect(opens, hasLength(1));
    await finish(t);
  });

  testWidgets('A hidden launcher that waits for nothing reads nothing', (
    t,
  ) async {
    final (api, watches, opens) = await launcher(t);
    await start(t, 'confirm-power-start');
    expect(api.asked, ['start']);
    hide(t);
    await t.pump(const Duration(seconds: 1));
    expect(watches.last.closed, isTrue);
    final reads = api.reads;
    api.state = 'ready';
    for (var i = 0; i < 30; i++) {
      await t.pump(const Duration(seconds: 1));
    }
    expect((api.reads, opens.length), (reads, 0));
    await finish(t);
  });

  testWidgets('Five minutes in the tray end the wait there', (t) async {
    final (api, watches, opens) = await launcher(t);
    await start(t, 'confirm-power-connect');
    hide(t);
    for (var i = 0; i < 303; i++) {
      await t.pump(const Duration(seconds: 1));
    }
    expect(watches.last.closed, isTrue);
    state(t, AppLifecycleState.inactive);
    state(t, AppLifecycleState.resumed);
    await t.pump();
    expect(find.byKey(const Key('cancel-start-qa-vm')), findsNothing);
    api.state = 'ready';
    watches.last.ready();
    for (var i = 0; i < 5; i++) {
      await t.pump(const Duration(seconds: 1));
    }
    expect(opens, isEmpty);
    await finish(t);
  });
}
