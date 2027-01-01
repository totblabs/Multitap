// A VM whose Proxmox the server does not use now (powerError
// 'proxmox_not_configured'): an administrator switched that Proxmox off, or a
// server from before 1.3.0 has none. It is connected to like any other; its
// power and its Console are not offered, and the reason is said where somebody
// looks for it. Fixtures only: no broker, Proxmox or window. Android's side is
// in test/android/android_without_proxmox_test.dart.
import 'package:flutter/foundation.dart'
    show debugDefaultTargetPlatformOverride;
import 'package:flutter/material.dart';
import 'package:flutter/rendering.dart' show RenderParagraph;
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/app.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/client_tray.dart';
import 'package:multitap_client/data/desktop_mapping.dart';
import 'package:multitap_client/data/session_windows.dart';
import 'package:multitap_client/l10n/l10n.dart';
import 'package:multitap_client/models/desktop_machine.dart';
import 'package:multitap_client/models/stream_preparation.dart';
import 'package:multitap_client/ui/app_theme.dart';
import 'package:multitap_client/ui/desktop_readiness.dart';
import 'package:multitap_client/ui/remote_view.dart';
import 'package:multitap_client/ui/workspace_shell.dart';

import 'auth_flow_test.dart' show TestBroker, TestLoginMemory, fixtureOrigin;
import 'helpers/both_devices.dart' show loadProductFonts;
import 'helpers/stream_connect_consent.dart' show acceptStreamConnect;
import 'pc_login_replacement_lifetime_test.dart'
    show NativePolicyBroker, QuietWatch;
import 'session_renewal_test.dart' show VirtualClock;

const proxmoxOff = 'proxmox_not_configured';
const _vm = 'pve-101', _pc = 'pc-00000000-0000-4000-8000-000000000001';

const withoutWhy = '지금은 Proxmox에 연결하지 않는 데스크톱이에요.';
const withoutAsk = '켜고 끄기와 Console은 관리자에게 문의하세요.';
const withoutBoth = '$withoutWhy\n$withoutAsk';

/// A desktop as the broker lists it. [host]: whether its Host is connected
/// (null: not said). [prepared]: what its stream waits for. [off]: its
/// Proxmox is not used, as a broker from 1.3.0 says it; [state] with it is
/// what one from before kept from earlier.
Map<String, dynamic> withoutProxmoxJson({
  String id = _vm,
  bool? host = true,
  bool ready = true,
  String? prepared,
  bool off = true,
  String? error,
  String? state,
  String? vmState,
  String? vmStateReason,
  Map<String, Object?>? extra,
}) => {
  'id': id,
  'name': '개발',
  'kind': id == _pc ? 'pc' : 'vm',
  'description': '',
  'os': 'Windows 11',
  'status': host == true ? 'ready' : 'host_offline',
  'canConnect': ready && host == true,
  'localPcApproved': id == _pc,
  'connectionModes': {'stream': ready && host == true},
  'powerState': state ?? (off ? 'unknown' : 'running'),
  'powerStale': off || error != null,
  'powerError': off ? proxmoxOff : error,
  'powerBusy': false,
  'powerCanForceStop': !off,
  'vmState': ?vmState,
  'vmStateReason': ?vmStateReason,
  // A server from 1.3.0 leaves these out while the Proxmox is switched off,
  // not while its settings cannot be read; one from before never does.
  'consoleBrowserProtocol': 'console-browser-v1',
  'consoleWebViewProtocol': 'console-webview-v1',
  if (prepared != null)
    'consolePreparation': {
      'supported': true,
      'available': false,
      'busy': false,
      'reason': prepared,
    },
  'display': {
    'supported': true,
    'activeCount': ready ? 1 : null,
    'stale': !ready,
    'checkedAt': '2027-01-01T00:00:00.000Z',
  },
  if (host != null)
    'host': {
      'connected': host,
      'capabilities': {
        'service': true,
        'interactiveSession': ready && host,
        'virtualDisplayReady': ready && host,
        'virtualMonitorControl': ready && host,
        'streaming': ready && host,
        'monitors': [
          if (ready && host)
            {'id': '0', 'width': 1920, 'height': 1080, 'primary': true},
        ],
      },
    },
  ...?extra,
};

BrokerDesktop listed(Map<String, dynamic> json) => BrokerDesktop.fromJson(json);
DesktopMachine _machine(Map<String, dynamic> json) =>
    machineFromBroker(listed(json));

List<ReadinessAction> _actions(DesktopReadiness r) => [
  ?r.primary,
  for (final check in r.checks) ?check.action,
];

/// What may still be offered: none of power, none of Console.
void _nothingButRefresh(DesktopReadiness r) => expect(
  _actions(r).where((action) => action != ReadinessAction.refresh),
  isEmpty,
  reason: '${r.headline} / ${r.detail}',
);

/// What the cards and their menus have for power and Console.
final powerOrConsole = find.byWidgetPredicate((widget) {
  final key = widget.key;
  return key is ValueKey<String> &&
      RegExp(
        r'^(emergency-console|desktop-power|start|'
        r'power-(start|shutdown|reboot|stop|power-cycle))-',
      ).hasMatch(key.value);
}, description: 'power or Console');

class _Tray implements ClientTray, TrayDesktops {
  void Function(String desktopId)? choose;
  final told = <String>[];
  @override
  void attachDesktops(void Function(String desktopId) onChosen) =>
      choose = onChosen;
  @override
  Future<void> showDesktops(List<TrayDesktop> desktops) async {}
  @override
  void attach(Future<void> Function() onHidden) {}
  @override
  Future<bool> balloon(String text) async {
    told.add(text);
    return true;
  }

  @override
  Future<bool> hasRemoteSessions() async => false;
  @override
  void dispose() {}
}

class _Broker extends TestBroker implements ConsoleWebViewBrokerApi {
  final powers = <String>[], consoles = <String>[];
  @override
  Future<BrokerPowerResult> requestPower(
    String token,
    String desktopId,
    String action,
  ) async {
    powers.add('$desktopId $action');
    throw const BrokerException(proxmoxOff, 409);
  }

  @override
  Future<BrokerConsoleWebViewGrant> createConsoleWebView(
    String token,
    String desktopId,
  ) async {
    consoles.add(desktopId);
    throw const BrokerException(proxmoxOff, 409);
  }

  @override
  Future<void> closeConsoleWebViews(
    String token,
    String desktopId, {
    String? ownerId,
  }) async {}
}

class _WindowsBroker extends NativePolicyBroker {
  _WindowsBroker(super.clock);
  List<BrokerDesktop> assigned = [];
  @override
  Future<List<BrokerDesktop>> desktops(String token) async => assigned;
  int consoles = 0;
  @override
  Future<BrokerConsoleWebViewGrant> createConsoleWebView(
    String token,
    String desktopId,
  ) async {
    consoles++;
    throw const BrokerException('invalid_response');
  }
}

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();

  group('what the list says', () {
    test('is a VM without a Proxmox only with that code, never a local PC', () {
      expect(_machine(withoutProxmoxJson()).withoutProxmox, isTrue);
      expect(_machine(withoutProxmoxJson(off: false)).withoutProxmox, isFalse);
      for (final error in ['power_status_unavailable', 'proxmox_offline']) {
        expect(
          _machine(withoutProxmoxJson(off: false, error: error)).withoutProxmox,
          isFalse,
        );
      }
      expect(_machine(withoutProxmoxJson(id: _pc)).withoutProxmox, isFalse);
    });

    test('is one sentence in two lines, in both languages', () {
      const error = BrokerException(proxmoxOff, 409);
      expect(error.message, withoutBoth);
      AppLanguageController.debugSystemLanguage = 'en';
      AppLanguageController.instance.debugReset();
      addTearDown(() {
        AppLanguageController.debugSystemLanguage = 'ko';
        AppLanguageController.instance.debugReset();
      });
      expect(
        error.message,
        "This desktop isn't connected to Proxmox right now.\n"
        'For power and Console, ask your administrator.',
      );
    });
  });

  group('readiness', () {
    // A broker from 1.3.0, and what one from before without a Proxmox keeps.
    for (final state in ['unknown', 'running', 'stopped']) {
      test('connects as ever with its Host there (power $state)', () {
        final r = DesktopReadiness.of(
          _machine(withoutProxmoxJson(state: state)),
        );
        expect(r.phase, TilePhase.ready);
        expect(r.canStream, isTrue);
        expect(r.headline, '연결 준비됨');
        expect(r.detail, l10n.serverSaysYouCanConnect);
        expect(r.checks.first.state, CheckState.ok);
        expect(r.checks.first.detail, '켜짐 · $withoutBoth');
        expect(_actions(r), isEmpty);
      });

      test('says whom to ask when its Host is away (power $state)', () {
        final r = DesktopReadiness.of(
          _machine(withoutProxmoxJson(host: false, state: state)),
        );
        expect(r.phase, TilePhase.attention);
        expect(r.chip, 'Host 연결 끊김');
        expect(r.headline, 'Host가 응답하지 않아요');
        expect(r.detail, withoutAsk);
        expect(r.primary, ReadinessAction.refresh);
        // Not said twice: the line above the rows names the administrator.
        expect(r.checks.first.state, CheckState.unknown);
        expect(r.checks.first.detail, withoutWhy);
        _nothingButRefresh(r);
      });
    }

    test('of a Host nobody heard of yet waits as before, and says why', () {
      final r = DesktopReadiness.of(_machine(withoutProxmoxJson(host: null)));
      expect(r.phase, TilePhase.waiting);
      expect(r.headline, l10n.checkingStatus);
      expect(r.checks.first.detail, withoutBoth);
      _nothingButRefresh(r);
    });

    for (final (reason, headline) in [
      ('windows_login_required', 'Windows 로그인 필요'),
      ('windows_session_locked', 'Windows가 잠겨 있어요'),
      ('reboot_required', 'Windows 다시 시작 필요'),
    ]) {
      test('$reason is for the administrator, without its button', () {
        final machine = _machine(
          withoutProxmoxJson(ready: false, prepared: reason),
        );
        final r = DesktopReadiness.of(machine);
        expect(
          machine.streamPreparation,
          StreamPreparation.fromCode(reason),
        );
        expect(r.phase, TilePhase.attention);
        expect(r.chip, '실행 중');
        expect(r.headline, headline);
        expect(r.detail, withoutAsk);
        expect(r.primary, ReadinessAction.refresh);
        _nothingButRefresh(r);
      });
    }

    test('the sign-in right after a start is a step, not a Console', () {
      final r = DesktopReadiness.of(
        _machine(
          withoutProxmoxJson(
            ready: false,
            vmState: 'preparing',
            vmStateReason: 'windows_login',
          ),
        ),
      );
      expect(r.phase, TilePhase.waiting);
      expect(r.progressLabel, isNotNull);
      _nothingButRefresh(r);
    });

    test('the moment after a connection is still "연결 준비됨"', () {
      final r = DesktopReadiness.of(
        _machine(
          withoutProxmoxJson(
            ready: false,
            extra: {
              'sessionCleanup': {
                'pending': true,
                'workerQuiescent': true,
                'phase': 'pending',
                'checkedAt': DateTime.now().toUtc().toIso8601String(),
              },
            },
          ),
        ),
      );
      expect((r.phase, r.settling), (TilePhase.ready, true));
      expect(r.headline, '연결 준비됨');
    });

    test('an update of its Host is an update, not a Host that is gone', () {
      final now = DateTime.now().toUtc();
      final r = DesktopReadiness.of(
        _machine(
          withoutProxmoxJson(
            host: false,
            extra: {
              'hostUpdate': {
                'protocol': 'host-update-v1',
                'connected': false,
                'supported': true,
                'version': '1.1.123',
                'latestVersion': '1.1.124',
                'newer': true,
                'available': true,
                'operation': {
                  'operationId': '00000000-0000-4000-8000-000000000001',
                  'status': 'installing',
                  'targetVersion': '1.1.124',
                  'checkedAt': now.toIso8601String(),
                },
              },
            },
          ),
        ),
        now: now,
      );
      expect(r.hostUpdating, isTrue);
      expect(r.headline, 'Host 업데이트 중');
      expect(r.checks[1].state, CheckState.pending);
      _nothingButRefresh(r);
    });

    test('any other reason, and a local PC, are told as before', () {
      for (final error in [null, 'power_status_unavailable']) {
        final signedOut = DesktopReadiness.of(
          _machine(
            withoutProxmoxJson(
              off: false,
              error: error,
              ready: false,
              prepared: 'windows_login_required',
            ),
          ),
        );
        expect(signedOut.primary, ReadinessAction.console);
        expect(signedOut.detail, 'Console에서 로그인하거나 다시 시작하세요.');
      }
      final away = DesktopReadiness.of(
        _machine(
          withoutProxmoxJson(
            off: false,
            error: 'power_status_unavailable',
            host: false,
          ),
        ),
      );
      expect(away.chip, '확인 중');
      expect(away.detail, '방금 켰다면 잠시 기다려 주세요.');
      expect(away.checks.first.detail, l10n.powerStateNotReceivedYet);
      // No server says it of a PC; if one did, it would mean nothing.
      final pc = DesktopReadiness.of(
        _machine(withoutProxmoxJson(id: _pc, host: false)),
      );
      expect(pc.detail, '방금 켰다면 잠시 기다려 주세요.');
      expect(pc.checks.first.detail, l10n.powerStateNotReceivedYet);
    });
  });

  group('the card', () {
    final opened = <String>[], asked = <String>[];
    setUp(() {
      opened.clear();
      asked.clear();
    });

    Future<void> show(
      WidgetTester t,
      List<DesktopMachine> machines, {
      Size size = const Size(1440, 900),
    }) async {
      t.view.devicePixelRatio = 1;
      t.view.physicalSize = size;
      addTearDown(t.view.reset);
      await t.pumpWidget(
        MaterialApp(
          theme: buildAppTheme(),
          home: WorkspaceShell(
            onSignOut: () {},
            onRefresh: () {},
            displayName: 'alice',
            serverOrigin: 'https://vdi.example.com',
            localMonitors: 1,
            machines: machines,
            busy: false,
            onPower: (id, action) async => asked.add('$id $action'),
            onOpenConsole: (machine) async {
              asked.add('${machine.id} console');
              return null;
            },
            onOpenWindow: (machine, _, _) async {
              opened.add(machine.id);
              return const SessionWindowOpenResult(opened: true);
            },
          ),
        ),
      );
      await t.pumpAndSettle();
    }

    Future<void> tap(WidgetTester t, String key) async {
      await t.tap(find.byKey(Key(key)));
      await t.pumpAndSettle();
    }

    testWidgets('has neither power nor Console, in no menu of it, and '
        'connects', (t) async {
      await show(t, [_machine(withoutProxmoxJson())]);
      expect(powerOrConsole, findsNothing);
      await tap(t, 'stream-modes-$_vm');
      expect(find.byKey(const Key('stream-mode-windowed')), findsOneWidget);
      expect(powerOrConsole, findsNothing);
      await t.sendKeyEvent(LogicalKeyboardKey.escape);
      await t.pumpAndSettle();
      await tap(t, 'desktop-more-$_vm');
      expect(find.byKey(const Key('details-$_vm')), findsOneWidget);
      expect(powerOrConsole, findsNothing);
      await tap(t, 'details-$_vm');
      final dialog = find.byKey(const Key('readiness-dialog'));
      expect(
        find.descendant(of: dialog, matching: find.text('켜짐 · $withoutBoth')),
        findsOneWidget,
      );
      expect(powerOrConsole, findsNothing);
      await t.sendKeyEvent(LogicalKeyboardKey.escape);
      await t.pumpAndSettle();
      await t.tap(find.byKey(const Key('open-$_vm')));
      await acceptStreamConnect(t, _vm);
      await t.pumpAndSettle();
      expect(opened, [_vm]);
      expect(asked, isEmpty);
      expect(t.takeException(), isNull);
    });

    testWidgets('of any other VM keeps both', (t) async {
      await show(t, [
        _machine(withoutProxmoxJson(off: false)),
      ]);
      await tap(t, 'stream-modes-$_vm');
      await tap(t, 'emergency-console-$_vm');
      await t.tap(find.text('Console로 열기').last);
      await t.pumpAndSettle();
      expect(asked, ['$_vm console']);
      await tap(t, 'desktop-more-$_vm');
      expect(find.byKey(const Key('desktop-power-$_vm')), findsOneWidget);
    });

    // The Host away: the one line on the card, in the app's own font at the
    // narrowest window.
    for (final size in const [Size(1440, 900), Size(820, 600)]) {
      testWidgets('says on one line whom to ask when its Host is away '
          '(${size.width.round()})', (t) async {
        await loadProductFonts();
        await show(t, [
          _machine(withoutProxmoxJson(host: false)),
          _machine(withoutProxmoxJson(id: 'pve-102')),
        ], size: size);
        final line = find.text(withoutAsk);
        expect(line, findsOneWidget);
        final paragraph = t.renderObject<RenderParagraph>(
          find.descendant(of: line, matching: find.byType(RichText)),
        );
        expect(paragraph.didExceedMaxLines, isFalse);
        expect(powerOrConsole, findsNothing);
        expect(t.takeException(), isNull);
      });
    }
  });

  // The list a moment old: it still offers what the server refuses now.
  group('the whole app', () {
    setUp(() {
      final messenger =
          TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
      for (final name in [
        'multitap/window',
        'multitap/window/events',
        'multitap/window/close',
      ]) {
        final channel = MethodChannel(name);
        messenger.setMockMethodCallHandler(
          channel,
          (call) async => name == 'multitap/window/close' ? true : null,
        );
        addTearDown(() => messenger.setMockMethodCallHandler(channel, null));
      }
    });

    Future<void> signIn(
      WidgetTester t,
      BrokerApi api,
      _Tray tray, {
      DateTime Function()? clock,
    }) async {
      t.view.physicalSize = const Size(1440, 900);
      t.view.devicePixelRatio = 1;
      addTearDown(t.view.reset);
      await t.pumpWidget(
        MultitapApp(
          api: api,
          serverOrigin: fixtureOrigin,
          loginMemory: TestLoginMemory(),
          confirmExit: true,
          tray: tray,
          clock: clock ?? DateTime.now,
          desktopWatchFactory: (_, _) => QuietWatch(),
        ),
      );
      await t.pumpAndSettle();
      await t.enterText(find.byKey(const Key('sign-in-id')), 'alice');
      await t.enterText(
        find.byKey(const Key('sign-in-password')),
        'secret-pass',
      );
      await t.tap(find.byKey(const Key('login-submit')));
      await t.pumpAndSettle();
      expect(find.byKey(const Key('workspace-account')), findsOneWidget);
    }

    Future<(_Broker, _Tray)> started(
      WidgetTester t,
      List<Map<String, dynamic>> list,
    ) async {
      final api = _Broker()..assigned = [for (final json in list) listed(json)];
      final tray = _Tray();
      await signIn(t, api, tray);
      return (api, tray);
    }

    Future<void> tap(WidgetTester t, String key) async {
      await t.tap(find.byKey(Key(key)));
      await t.pumpAndSettle();
    }

    final off = withoutProxmoxJson(), on = withoutProxmoxJson(off: false);

    testWidgets('a power press the server refuses is told in the sentence', (
      t,
    ) async {
      final (api, _) = await started(t, [on]);
      await tap(t, 'desktop-more-$_vm');
      await tap(t, 'desktop-power-$_vm');
      await tap(t, 'power-reboot-$_vm');
      await tap(t, 'confirm-power-reboot-$_vm');
      expect(api.powers, ['$_vm reboot']);
      expect(find.textContaining(withoutBoth), findsOneWidget);
      expect(find.textContaining(proxmoxOff), findsNothing);
    });

    testWidgets('a power question that is open while the Proxmox goes sends '
        'nothing and says why', (t) async {
      final (api, tray) = await started(t, [on, withoutProxmoxJson(id: 'pve-7')]);
      await tap(t, 'desktop-more-$_vm');
      await tap(t, 'desktop-power-$_vm');
      await tap(t, 'power-reboot-$_vm');
      // The list is read again beneath it: a choice in the tray menu does.
      api.assigned = [listed(off)];
      tray.choose!('pve-7');
      await t.pumpAndSettle();
      // What is said of that one, which is no longer listed.
      ScaffoldMessenger.of(
        t.element(find.byKey(const Key('workspace-account'))),
      ).clearSnackBars();
      await t.pumpAndSettle();
      await tap(t, 'confirm-power-reboot-$_vm');
      expect(api.powers, isEmpty);
      expect(find.textContaining(withoutBoth), findsOneWidget);
    });

    testWidgets('a Console press reads the list first, and asks the server '
        'for none', (t) async {
      final (api, _) = await started(t, [on]);
      api.assigned = [listed(off)];
      await tap(t, 'stream-modes-$_vm');
      await tap(t, 'emergency-console-$_vm');
      await t.tap(find.text('Console로 열기').last);
      await t.pumpAndSettle();
      expect(api.consoles, isEmpty);
      expect(find.textContaining(withoutBoth), findsOneWidget);
      expect(find.textContaining('이 서버에서는'), findsNothing);
    });

    testWidgets('a Console the server itself refuses is told the same', (
      t,
    ) async {
      final (api, _) = await started(t, [on]);
      await tap(t, 'stream-modes-$_vm');
      await tap(t, 'emergency-console-$_vm');
      await t.tap(find.text('Console로 열기').last);
      await t.pumpAndSettle();
      expect(api.consoles, [_vm]);
      expect(find.textContaining(withoutBoth), findsOneWidget);
    });

    // Windows of their own exist only over the real HTTP client.
    testWidgets('a remote window that is open and asks for the Console is '
        'answered beside the tray', (t) async {
      debugDefaultTargetPlatformOverride = TargetPlatform.windows;
      SessionWindows.listen(); // as main.dart does
      final messenger =
          TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
      messenger.setMockMethodCallHandler(
        SessionWindows.channel,
        (_) async => null,
      );
      try {
        final clock = VirtualClock(), tray = _Tray();
        final api = _WindowsBroker(clock)..assigned = [listed(off)];
        await signIn(t, api, tray, clock: clock.call);
        await messenger.handlePlatformMessage(
          SessionWindows.channel.name,
          SessionWindows.channel.codec.encodeMethodCall(
            const MethodCall('consoleRequested', {'desktopId': _vm}),
          ),
          (_) {},
        );
        await t.pumpAndSettle();
        expect(tray.told, [withoutBoth]);
        expect(api.consoles, 0);
        await t.pumpWidget(const SizedBox.shrink());
        await t.pumpAndSettle();
      } finally {
        SessionWindows.channel.setMethodCallHandler(null);
        messenger.setMockMethodCallHandler(SessionWindows.channel, null);
        debugDefaultTargetPlatformOverride = null;
      }
    });

    testWidgets('a choice in the tray menu connects where the Host is there, '
        'and says why where it is not', (t) async {
      final (api, tray) = await started(t, [
        off,
        withoutProxmoxJson(id: 'pve-7', host: false),
      ]);
      tray.choose!('pve-7');
      await t.pumpAndSettle();
      final dialog = find.byKey(const Key('readiness-dialog'));
      expect(
        find.descendant(of: dialog, matching: find.textContaining(withoutAsk)),
        findsOneWidget,
      );
      expect(
        find.descendant(of: dialog, matching: find.textContaining(withoutWhy)),
        findsOneWidget,
      );
      for (final action in ['start', 'reboot', 'console']) {
        expect(find.byKey(Key('readiness-action-$action')), findsNothing);
      }
      await t.sendKeyEvent(LogicalKeyboardKey.escape);
      await t.pumpAndSettle();
      tray.choose!(_vm);
      await t.pumpAndSettle();
      await acceptStreamConnect(t, _vm);
      expect(t.widget<RemoteView>(find.byType(RemoteView)).machine.id, _vm);
      for (var n = 0; n < 40 && api.connects == 0; n++) {
        await t.pump(const Duration(milliseconds: 50));
      }
      expect(api.connects, 1);
      await t.pumpWidget(const SizedBox.shrink());
      await t.pump(const Duration(seconds: 10));
    });
  });
}
