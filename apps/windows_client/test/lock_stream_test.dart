// lock-stream-v1: a desktop whose Windows is locked (a local PC, a VM) is
// connected to like any other, and its stream shows Windows' own lock screen. What the list makes of
// it, what the connect request asks, and the Windows view while the Host says
// that Windows is locked. The broker, the socket, the decoder and the window
// are fixtures: nothing here locks or unlocks a Windows. Android's side is in
// test/android/android_lock_stream_test.dart, the mouse lock in
// test/pointer_hold_test.dart.
import 'dart:async';
import 'dart:convert';

import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/desktop_mapping.dart';
import 'package:multitap_client/data/initial_viewport.dart';
import 'package:multitap_client/data/lock_stream.dart';
import 'package:multitap_client/data/remote_session.dart';
import 'package:multitap_client/data/session_windows.dart';
import 'package:multitap_client/data/stream_display_entry.dart';
import 'package:multitap_client/l10n/l10n.dart';
import 'package:multitap_client/models/desktop_machine.dart';
import 'package:multitap_client/models/session_display_mode.dart';
import 'package:multitap_client/models/stream_options.dart';
import 'package:multitap_client/ui/app_theme.dart';
import 'package:multitap_client/ui/desktop_readiness.dart';
import 'package:multitap_client/ui/remote_view.dart';
import 'package:multitap_client/ui/workspace_shell.dart';

import 'power_api_test.dart' show ApiClient;
import 'remote_session_test.dart' show SessionSocket, flush, packet;
import 'track_stream_test.dart' as track;
import 'viewport_session_test.dart' show ResizeMedia, startInfo;

const _origin = 'https://fixture.invalid';
const _pcId = 'pc-a1234567-89ab-cdef-8123-0123456789ab';
const _sessionId = 'aaaaaaaa-aaaa-aaaa-aaaa-aaaaaaaaaaaa';

/// What a broker with lock-stream-v1 lists of a desktop. [locked]: with the fields
/// its Host gives for a stream opened now laid over the report.
Map<String, Object?> _capabilities({
  bool locked = false,
  bool marker = true,
  bool tracks = false,
  bool initial = true,
}) => {
  'service': true,
  'interactiveSession': true,
  'streaming': true,
  'virtualDisplayReady': true,
  'virtualMonitorControl': true,
  'dynamicResolution': true,
  'viewportProvisioning': true,
  'resizeProtocol': 'epoch-v1',
  if (initial) 'initialViewportProtocol': 'epoch-v1',
  if (tracks) 'videoTrackProtocol': 'tracks-v1',
  if (tracks) 'trackViewportProvisioning': true,
  'monitors': [
    {'id': '0', 'width': 1920, 'height': 1080, 'primary': true},
  ],
  if (marker) 'lockStreamProtocol': lockStreamProtocol,
  if (locked) 'windowsLocked': true,
  if (locked) 'consoleRecoveryReason': 'windows_session_locked',
};

Map<String, dynamic> _desktop(
  Map<String, Object?> capabilities, {
  String kind = 'pc',
  bool connects = true,
  bool prepared = false,
}) => {
  'id': kind == 'pc' ? _pcId : 'pve-149',
  'name': 'TOWER-PC',
  'kind': kind,
  'description': '',
  'os': 'Windows',
  'status': 'ready',
  'canConnect': connects,
  'localPcApproved': kind == 'pc',
  'connectionModes': {'stream': connects},
  // Every broker goes on naming why the Console cannot be taken over.
  'consolePreparation': {
    'supported': true,
    'available': false,
    'busy': false,
    'reason': prepared ? 'windows_session_locked' : 'console_ready',
  },
  'display': {
    'supported': true,
    'activeCount': 1,
    'stale': false,
    'checkedAt': '2026-10-24T00:00:00.000Z',
  },
  'host': {'connected': true, 'capabilities': capabilities},
  if (kind == 'vm') ...{
    'powerState': 'running',
    'powerStale': false,
    'powerCheckedAt': '2026-10-24T00:00:00.000Z',
  },
};

DesktopMachine _machine({
  bool locked = false,
  bool tracks = false,
  bool initial = true,
  String kind = 'pc',
}) => machineFromBroker(
  BrokerDesktop.fromJson(
    _desktop(
      _capabilities(locked: locked, tracks: tracks, initial: initial),
      kind: kind,
    ),
  ),
);

/// The list of a PC that is locked and whose Host or server is an older one.
DesktopMachine _olderLocked() =>
    machineFromBroker(BrokerDesktop.fromJson(_olderLockedJson()));

Map<String, dynamic> _olderLockedJson() => _desktop(
  const {
    'service': true,
    'interactiveSession': false,
    'streaming': false,
    'virtualDisplayReady': false,
    'consoleRecoveryReason': 'windows_session_locked',
    'monitors': <Object>[],
  },
  connects: false,
  prepared: true,
);

Map<String, dynamic> _grant({bool lock = true}) => {
  'sessionId': 'lock-session',
  'webSocketUrl': 'wss://fixture.invalid/api/v1/sessions/lock-session',
  'mode': 'stream',
  'options': const StreamOptions().toJson(),
  if (lock) 'lockStreamProtocol': lockStreamProtocol,
};

Future<(List<Map>, BrokerConnection)> _connect(
  Map<String, Object?> capabilities,
  List<(int, Map<String, dynamic>)> replies, {
  String kind = 'pc',
}) async {
  final client = ApiClient()
    ..responses.add((
      200,
      {
        'desktops': [_desktop(capabilities, kind: kind)],
      },
    ))
    ..responses.addAll(replies);
  final api = HttpBrokerApi(origin: Uri.parse(_origin), client: client);
  await api.desktops('fixture');
  final connection = await api.connect(
    'fixture',
    kind == 'pc' ? _pcId : 'pve-149',
  );
  return (
    [
      for (final item in client.requests.skip(1))
        jsonDecode(item.body.toString()) as Map,
    ],
    connection,
  );
}

Map<String, Object> _word(String state, {String session = 'lock-session'}) => {
  'type': 'stream.lock',
  'sessionId': session,
  'state': state,
};

class _Rig {
  _Rig({
    bool granted = true,
    this.scale,
    bool caret = false,
    bool two = false,
  }) : connection = BrokerConnection(
        sessionId: 'lock-session',
        webSocketUrl: Uri.parse(
          'wss://fixture.invalid/api/v1/sessions/lock-session',
        ),
        epochMedia: true,
        viewportProvisioning: true,
        lockStream: granted,
        displayScaleControl: true,
        displayScale: scale,
        caret: caret,
        trackPlan: two ? track.plan() : null,
        options: two ? track.options : const StreamOptions(),
      );
  final int? scale;
  final BrokerConnection connection;
  final socket = SessionSocket();
  final media = ResizeMedia();
  late final session = RemoteSession(
    connection: connection,
    token: 'fixture-only-not-a-real-token',
    media: connection.trackPlan == null ? media : track.TrackMedia(),
    dialer: (_, _) async => socket,
  );

  List<Map<String, dynamic>> sent(String type) => [
    for (final event in socket.sent)
      if (event['type'] == type) event,
  ];

  void say(Map<String, Object?> message) =>
      socket.incoming.add(jsonEncode(message));

  Future<void> start({String? before}) async {
    unawaited(session.start());
    await flush();
    if (before != null) say(_word(before));
    say(startInfo);
    await flush();
    socket.incoming.add(packet());
    await flush();
    expect(session.frameReady, isTrue);
  }

  Future<void> close() async {
    await session.close();
    await media.events.close();
  }
}

/// The Windows view over one such session.
class _View {
  _View(this.tester, {bool granted = true, bool two = false})
    : rig = _Rig(granted: granted, two: two);
  final WidgetTester tester;
  final _Rig rig;
  final order = <String>[];

  /// The window is asked its two monitors: it has one.
  Object? monitors;

  List<Map<String, dynamic>> get sizes => rig.sent('stream.resize');
  RemoteSession get session => rig.session;

  void window() {
    tester.view.devicePixelRatio = 1;
    tester.view.physicalSize = const Size(1280, 720);
    addTearDown(tester.view.reset);
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    const channel = MethodChannel('multitap/window');
    const events = MethodChannel('multitap/window/events');
    messenger.setMockMethodCallHandler(channel, (call) async {
      order.add(call.method);
      if (call.method == 'monitorLayout') {
        if (monitors == null) {
          throw PlatformException(code: 'local_display_layout_unsupported');
        }
        return monitors;
      }
      return call.method == 'fullscreen' ? call.arguments == true : false;
    });
    messenger.setMockMethodCallHandler(events, (_) async => null);
    addTearDown(() {
      messenger.setMockMethodCallHandler(channel, null);
      messenger.setMockMethodCallHandler(events, null);
    });
  }

  Future<void> mount({
    DesktopMachine? machine,
    Future<DesktopMachine> Function()? refresh,
    bool tracks = false,
    Future<void> Function()? console,
  }) async {
    window();
    await tester.pumpWidget(
      MaterialApp(
        home: RemoteView(
          machine: machine ?? _machine(initial: false),
          initialDisplayMode: SessionDisplayMode.windowed,
          load: () async => rig.session,
          onRefreshDesktop: refresh,
          onOpenConsole: console,
          onConnectTracks: tracks
              ? (_, _) async => throw const BrokerException('network_error')
              : null,
        ),
      ),
    );
    await settle();
  }

  Future<void> settle() async {
    for (var i = 0; i < 6; i++) {
      await tester.pump(const Duration(milliseconds: 1));
    }
  }

  Future<void> say(Map<String, Object?> message) async {
    rig.say(message);
    await settle();
  }

  Future<void> picture() async {
    await say(startInfo);
    rig.socket.incoming.add(packet());
    await settle();
    // The first size this window asks for is the one the stream has.
    await tester.pump(const Duration(seconds: 1));
    await settle();
    expect(session.frameReady, isTrue);
  }

  Future<void> sized(Size size) async {
    tester.view.physicalSize = size;
    await settle();
    await tester.pump(const Duration(seconds: 1));
    await settle();
  }

  Future<void> refuse([String reason = 'desktop_unavailable']) => say({
    'type': 'stream.resize.failed',
    'requestId': sizes.last['requestId'],
    'unchanged': true,
    'reason': reason,
  });

  Future<void> close() async {
    await tester.pumpWidget(const SizedBox.shrink());
    unawaited(session.close());
    await tester.pump(const Duration(seconds: 3));
    await tester.pump();
    unawaited(rig.media.events.close());
  }
}

class _Launcher {
  _Launcher(this.machine);
  DesktopMachine machine;
  final asked = <String>[], opened = <SessionDisplayMode>[];

  Future<void> _power(String id, String action) async =>
      asked.add('$id $action');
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
          machines: [machine],
          busy: false,
          onPower: _power,
          onOpenWindow: _open,
        ),
      ),
    );
    await tester.pump();
    await tester.pump(const Duration(milliseconds: 300));
    await tester.pump();
  }
}

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();

  group('List', () {
    test('a locked PC is ready, and its card says that it is locked', () {
      final machine = _machine(locked: true);
      expect(machine.windowsLocked, isTrue);
      expect(machine.isReady, isTrue);
      final r = DesktopReadiness.of(machine);
      expect(r.phase, TilePhase.ready);
      expect(r.canStream, isTrue);
      expect(r.primary, isNull);
      expect(r.headline, 'Windows가 잠겨 있어요');
      expect(r.detail, '연결한 뒤 잠금을 해제하세요.');
      // Every copy of the entry keeps it.
      for (final copy in [
        machine.withPower(
          state: 'running',
          checkedAt: null,
          stale: false,
          busy: false,
        ),
        machine.withDisplay(machine.display),
        machine.withResources(machine.resources),
        machine.withOrganize(machine.organize),
        machine.withHostUpdate(machine.hostUpdate),
      ]) {
        expect(copy.windowsLocked, isTrue);
      }
      // Unlocked, it is the card of every other desktop.
      final open = DesktopReadiness.of(_machine());
      expect(open.headline, '연결 준비됨');
      expect(_machine().windowsLocked, isFalse);
    });

    test('the same in English', () {
      AppLanguageController.debugSystemLanguage = 'en';
      AppLanguageController.instance.debugReset();
      addTearDown(() {
        AppLanguageController.debugSystemLanguage = null;
        AppLanguageController.instance.debugReset();
      });
      final r = DesktopReadiness.of(_machine(locked: true));
      expect(r.headline, 'Windows is locked');
      expect(r.detail, 'Connect, then unlock it.');
    });

    test('a locked VM is the same card: it connects, and nothing sends the '
        'person to the Console', () {
      final machine = _machine(locked: true, kind: 'vm');
      expect(machine.windowsLocked, isTrue);
      final r = DesktopReadiness.of(machine);
      expect(r.phase, TilePhase.ready);
      expect(r.canStream, isTrue);
      expect(r.primary, isNull);
      expect(r.headline, 'Windows가 잠겨 있어요');
      expect(r.detail, '연결한 뒤 잠금을 해제하세요.');
      expect(
        DesktopReadiness.of(_machine(kind: 'vm')).headline,
        '연결 준비됨',
      );
    });

    test('only from a server that says both', () {
      for (final value in <Object?>[
        null,
        'lock-stream-v1',
        const {'windowsLocked': true},
        const {'windowsLocked': true, 'lockStreamProtocol': 'lock-stream-v2'},
        const {'windowsLocked': 'yes', 'lockStreamProtocol': 'lock-stream-v1'},
      ]) {
        expect(windowsLockedAdvertised(value), isFalse, reason: '$value');
      }
    });

    test('an older Host or server: the locked card of before', () {
      final machine = _olderLocked();
      expect(machine.windowsLocked, isFalse);
      expect(machine.isReady, isFalse);
      final r = DesktopReadiness.of(machine);
      expect(r.phase, TilePhase.attention);
      expect(r.headline, 'Windows가 잠겨 있어요');
      expect(r.canStream, isFalse);
      expect(r.primary, isNot(ReadinessAction.console));
    });

    test('an older Host that the newest one replaces: its card says what that '
        'brings', () {
      const update = {
        'protocol': 'host-update-v1',
        'connected': true,
        'supported': true,
        'version': '1.1.121',
        'latestVersion': '1.1.123',
        'newer': true,
        'available': true,
        'streamsLocked': true,
      };
      DesktopReadiness read(
        Map<String, Object?> more, {
        String kind = 'pc',
      }) => DesktopReadiness.of(
        machineFromBroker(
          BrokerDesktop.fromJson({
            ..._olderLockedJson(),
            'kind': kind,
            'hostUpdate': {...update, ...more},
          }),
        ),
      );
      const before = '잠금을 해제하면 연결할 수 있어요.';
      final r = read(const {});
      expect(r.headline, 'Windows가 잠겨 있어요');
      expect(r.detail, 'Host를 업데이트하면 잠겨 있어도 연결돼요.');
      expect(r.checks.any((check) => check.detail.endsWith(r.detail)), isTrue);
      // Not where the newest Host does not bring it, or the server did not
      // say so, or nothing can be updated now, or the desktop is a VM.
      expect(read(const {'streamsLocked': false}).detail, before);
      expect(read(const {'streamsLocked': null}).detail, before);
      expect(read(const {'available': false}).detail, before);
      final vm = read(const {}, kind: 'vm');
      expect(vm.detail, 'Console에서 잠금을 해제하세요.');
      expect(vm.canStream, isFalse);
      AppLanguageController.debugSystemLanguage = 'en';
      AppLanguageController.instance.debugReset();
      addTearDown(() {
        AppLanguageController.debugSystemLanguage = null;
        AppLanguageController.instance.debugReset();
      });
      expect(read(const {}).detail, 'Update its Host to connect while locked.');
    });

    testWidgets('a PC has no Console, also where a server of before names '
        'one', (tester) async {
      final desktop = BrokerDesktop.fromJson({
        ..._olderLockedJson(),
        'consoleWebViewProtocol': 'console-webview-v1',
      });
      expect(desktop.consoleWebViewSupported, isFalse);
      final launcher = _Launcher(machineFromBroker(desktop));
      await launcher.show(tester);
      expect(find.text('Windows가 잠겨 있어요'), findsOneWidget);
      expect(find.textContaining('Console'), findsNothing);
      expect(launcher.opened, isEmpty);
    });

    for (final kind in ['pc', 'vm']) {
      testWidgets('the card of a locked $kind shows it and its button '
          'connects', (tester) async {
        final launcher = _Launcher(_machine(locked: true, kind: kind));
        final id = launcher.machine.id;
        await launcher.show(tester);
        expect(find.text('Windows가 잠겨 있어요'), findsOneWidget);
        expect(find.text('연결한 뒤 잠금을 해제하세요.'), findsOneWidget);
        await tester.tap(find.byKey(Key('open-$id')));
        await tester.pumpAndSettle();
        final agree = find.byKey(Key('confirm-connect-$id'));
        if (agree.evaluate().isNotEmpty) {
          await tester.tap(agree);
          await tester.pumpAndSettle();
        }
        expect(launcher.opened, hasLength(1));
        expect(tester.takeException(), isNull);
      });
    }
  });

  group('Connection', () {
    test('asked for only where the list shows it, and never again after it '
        'was refused', () async {
      final asked = await _connect(_capabilities(), [(200, _grant())]);
      expect(asked.$1.single['lockStreamProtocol'], 'lock-stream-v1');
      expect(asked.$2.lockStream, isTrue);
      final older = await _connect(_capabilities(marker: false), [
        (200, _grant(lock: false)),
      ]);
      expect(older.$1.single.containsKey('lockStreamProtocol'), isFalse);
      expect(older.$2.lockStream, isFalse);
      // The server may leave it out (the Host changed meanwhile).
      final left = await _connect(_capabilities(), [
        (200, _grant(lock: false)),
      ]);
      expect(left.$2.lockStream, isFalse);
      final retried = await _connect(_capabilities(), [
        (
          400,
          {
            'error': {'code': 'unexpected_field'},
          },
        ),
        (200, _grant(lock: false)),
      ]);
      expect(retried.$1.last.containsKey('lockStreamProtocol'), isFalse);
      expect(retried.$2.lockStream, isFalse);
    });

    test('a grant nobody asked for, or of another version, is refused', () {
      final origin = Uri.parse(_origin);
      expect(
        () => BrokerConnection.fromJson(_grant(), origin),
        throwsA(isA<BrokerException>()),
      );
      expect(
        () => BrokerConnection.fromJson(
          {..._grant(), 'lockStreamProtocol': 'lock-stream-v2'},
          origin,
          requestedLockStream: true,
        ),
        throwsA(isA<BrokerException>()),
      );
    });

    test('two monitors ask for it too', () async {
      final client = ApiClient()
        ..responses.add((
          200,
          {
            'desktops': [_desktop(_capabilities(tracks: true))],
          },
        ));
      client.responses.add((
        200,
        {...track.response(), 'lockStreamProtocol': lockStreamProtocol},
      ));
      final api = HttpBrokerApi(
        origin: Uri.parse('https://cloud.example.com'),
        client: client,
      );
      await api.desktops('fixture');
      final connection = await api.connectTracks(
        'fixture',
        _pcId,
        track.plan(),
        track.options,
      );
      expect(
        (jsonDecode(client.requests.last.body.toString())
            as Map)['lockStreamProtocol'],
        'lock-stream-v1',
      );
      expect(connection.lockStream, isTrue);
    });
  });

  group('Session', () {
    test('the Host may say it before the first picture, and a word this app '
        'does not know changes nothing', () async {
      final rig = _Rig();
      await rig.start(before: 'locked');
      expect(rig.session.windowsLock, WindowsLock.locked);
      expect(rig.session.lockHolds, isTrue);
      // The session also tells of its own statistics now and then.
      final told = <WindowsLock?>{};
      rig.session.addListener(() => told.add(rig.session.windowsLock));
      rig.say(_word('locked'));
      rig.say(_word('screensaver'));
      rig.say(_word('ready', session: 'another-session'));
      await flush();
      expect(rig.session.windowsLock, WindowsLock.locked);
      expect(told.difference({WindowsLock.locked}), isEmpty);
      rig.say(_word('unlocked'));
      await flush();
      expect(rig.session.lockHolds, isTrue, reason: 'its screens come back');
      rig.say(_word('ready'));
      await flush();
      expect(rig.session.lockHolds, isFalse);
      expect(rig.session.closed, isFalse);
      await rig.close();
    });

    test('a connection that did not ask takes no such word', () async {
      final rig = _Rig(granted: false);
      await rig.start();
      rig.say(_word('locked'));
      await flush();
      expect(rig.session.windowsLock, isNull);
      expect(rig.session.closed, isFalse);
      await rig.close();
    });

    test('no size and no scale is sent while it is locked; the scale goes '
        'once after it', () async {
      final rig = _Rig(scale: 150);
      await rig.start(before: 'locked');
      expect(await rig.session.resizeViewport(1600, 900), isFalse);
      // The size the stream has needs nothing.
      expect(await rig.session.resizeViewport(1280, 720), isTrue);
      expect(rig.session.requestDisplayScale(125), isTrue);
      await flush();
      expect(rig.sent('stream.resize'), isEmpty);
      expect(rig.sent('display.scale'), isEmpty);
      expect(rig.session.displayScaleWanted, 125);
      for (final state in ['unlocked', 'display_failed']) {
        rig.say(_word(state));
        await flush();
      }
      expect(rig.sent('display.scale'), [
        {'type': 'display.scale', 'scale': 125},
      ]);
      // A lock that changed nothing of it asks for nothing.
      rig.say({
        'type': 'display.scale.applied',
        'protocol': 'display-scale-v1',
        'sessionId': 'lock-session',
        'ok': true,
        'scale': 125,
        'maximum': 200,
        'code': 0,
      });
      await flush();
      expect(rig.session.displayScaleApplied?.scale, 125);
      for (final state in ['locked', 'unlocked', 'ready']) {
        rig.say(_word(state));
        await flush();
      }
      expect(rig.sent('display.scale'), hasLength(1));
      await rig.close();
    });

    test('the caret of the desktop is not the one of the sign-in field, and '
        'is watched again after it', () async {
      final rig = _Rig(caret: true);
      await rig.start();
      expect(rig.session.watchCaret(true), isTrue);
      rig.say({
        'type': 'caret',
        'sessionId': 'lock-session',
        'has': true,
        'x': 1200,
        'y': 700,
        'w': 1,
        'h': 16,
        'sw': 1280,
        'sh': 720,
      });
      await flush();
      expect(rig.session.caretUpdates.value, isNotNull);
      rig.say(_word('locked'));
      await flush();
      expect(rig.session.caretUpdates.value, isNull);
      rig.say(_word('ready'));
      await flush();
      expect(
        [for (final watch in rig.sent('caret.watch')) watch['on']],
        [true, true],
      );
      await rig.close();
    });
  });

  group('Window', () {
    testWidgets('a lock during a stream: the window asks for its size once '
        'Windows is unlocked, and nothing ends', (tester) async {
      final view = _View(tester);
      await view.mount();
      await view.picture();
      expect(view.sizes, isEmpty);
      await view.say(_word('locked'));
      await view.sized(const Size(1600, 900));
      await view.sized(const Size(1440, 810));
      await tester.pump(const Duration(minutes: 11));
      expect(view.sizes, isEmpty);
      await view.say(_word('unlocked'));
      await tester.pump(const Duration(seconds: 1));
      expect(view.sizes, isEmpty);
      await view.say(_word('ready'));
      await tester.pump(const Duration(seconds: 1));
      await view.settle();
      expect(
        [
          for (final size in view.sizes) [size['width'], size['height']],
        ],
        [
          [1440, 810],
        ],
      );
      expect(view.session.closed, isFalse);
      await view.close();
    });

    // A stream of two monitors ends with the lock. Connecting again opens the
    // lock screen, where the PC can show it. One monitor goes on over a lock:
    // its end is a sign-out, or a lock screen that asks for Ctrl+Alt+Del.
    for (final (granted, two) in [(true, true), (true, false), (false, false)]) {
      testWidgets('the card of a stream of ${two ? 2 : 1} that ended, '
          '${granted ? 'on a PC that streams its lock screen' : 'on an older one'}', (
        tester,
      ) async {
        final view = _View(tester, granted: granted, two: two);
        await view.mount();
        if (!two) await view.picture();
        await view.say({
          'type': 'stream.unavailable',
          'sessionId': 'lock-session',
          'reason': 'no_interactive_session',
        });
        await tester.pump(const Duration(seconds: 1));
        expect(
          find.text(
            'Windows가 로그아웃됐거나 잠겨 있어요.\n'
            '${two ? '잠겼으면 다시 연결해 잠금을 해제하세요.' : '로컬 PC에서 직접 로그인하세요.'}',
          ),
          findsOneWidget,
        );
        expect(find.textContaining('Console'), findsNothing);
        await view.close();
      });
    }

    // A VM has its Console too, for a Windows that is signed out.
    for (final (granted, two) in [(true, true), (true, false), (false, false)]) {
      testWidgets('the same of a VM and ${two ? 2 : 1}, '
          '${granted ? 'whose lock screen is streamed' : 'on an older Host'}', (
        tester,
      ) async {
        final view = _View(tester, granted: granted, two: two);
        var consoles = 0;
        await view.mount(
          machine: _machine(initial: false, kind: 'vm'),
          console: () async => consoles++,
        );
        if (!two) await view.picture();
        await view.say({
          'type': 'stream.unavailable',
          'sessionId': 'lock-session',
          'reason': 'no_interactive_session',
        });
        await tester.pump(const Duration(seconds: 1));
        expect(
          find.text(
            'Windows가 로그아웃됐거나 잠겨 있어요.\n'
            '${two ? '다시 연결하거나 Console로 여세요.' : 'Console로 열어 로그인하세요.'}',
          ),
          findsOneWidget,
        );
        await tester.tap(find.text('Console로 열기'));
        await tester.pump();
        expect(consoles, 1);
        await view.close();
      });
    }

    // A VM whose Proxmox is not used now has none either: no button, and no
    // word about one that is not there.
    for (final two in [false, true]) {
      testWidgets('the same of a VM without a Proxmox and ${two ? 2 : 1}', (
        tester,
      ) async {
        final view = _View(tester, two: two);
        await view.mount(
          machine: _machine(initial: false, kind: 'vm').withPower(
            state: 'unknown',
            checkedAt: null,
            stale: true,
            busy: false,
            error: 'proxmox_not_configured',
          ),
          console: () async => fail('no Console is offered'),
        );
        if (!two) await view.picture();
        await view.say({
          'type': 'stream.unavailable',
          'sessionId': 'lock-session',
          'reason': 'no_interactive_session',
        });
        await tester.pump(const Duration(seconds: 1));
        expect(
          find.text(
            'Windows가 로그아웃됐거나 잠겨 있어요.\n'
            '${two ? '잠겼으면 다시 연결해 잠금을 해제하세요.' : 'Console은 관리자에게 문의하세요.'}',
          ),
          findsOneWidget,
        );
        expect(find.text('Console로 열기'), findsNothing);
        await view.close();
      });
    }

    testWidgets('a size refused on the way into the lock is asked for again, '
        'without a word about it', (tester) async {
      final view = _View(tester);
      await view.mount();
      await view.picture();
      await view.sized(const Size(1600, 900));
      expect(view.sizes, hasLength(1));
      await view.say(_word('locked'));
      await view.refuse();
      await tester.pump(const Duration(seconds: 2));
      await view.settle();
      expect(view.sizes, hasLength(1));
      expect(view.session.resizeError, isNull);
      expect(find.byKey(const Key('viewport-status')), findsNothing);
      await view.say(_word('ready'));
      await tester.pump(const Duration(seconds: 1));
      await view.settle();
      expect(view.sizes, hasLength(2));
      expect([view.sizes.last['width'], view.sizes.last['height']], [1600, 900]);
      expect(view.session.closed, isFalse);
      await view.close();
    });

    testWidgets('twice refused before the word came: still asked again', (
      tester,
    ) async {
      final view = _View(tester);
      await view.mount();
      await view.picture();
      await view.sized(const Size(1600, 900));
      await view.refuse();
      await tester.pump(const Duration(seconds: 1));
      await view.settle();
      await view.refuse();
      await tester.pump(const Duration(seconds: 1));
      await view.settle();
      expect(view.sizes, hasLength(2));
      // As with every older Host: that size is not asked for a third time.
      await tester.pump(const Duration(seconds: 5));
      await view.settle();
      expect(view.sizes, hasLength(2));
      await view.say(_word('locked'));
      expect(view.session.resizeError, isNull);
      await view.say(_word('ready'));
      await tester.pump(const Duration(seconds: 1));
      await view.settle();
      expect(view.sizes, hasLength(3));
      await view.close();
    });

    testWidgets('the display that failed is tried again for a size: refused '
        'without a word, asked again once it is ready, and never for ever', (
      tester,
    ) async {
      final view = _View(tester);
      await view.mount();
      await view.picture();
      final status = find.byKey(const Key('viewport-status'));
      Future<void> later() async {
        await tester.pump(const Duration(seconds: 2));
        await view.settle();
      }

      for (final state in ['locked', 'unlocked', 'display_failed']) {
        await view.say(_word(state));
      }
      await later();
      expect(view.sizes, isEmpty);
      // The Host says "unlocked" before it refuses the size, and tries then.
      await view.sized(const Size(1600, 900));
      expect(view.sizes, hasLength(1));
      await view.say(_word('unlocked'));
      await view.refuse();
      await later();
      expect(view.sizes, hasLength(1));
      expect(view.session.resizeError, isNull);
      expect(status, findsNothing);
      // In vain: the window asks by itself, twice, and the Host only refuses.
      await view.say(_word('display_failed'));
      for (var asked = 2; asked <= 3; asked++) {
        await later();
        expect(view.sizes, hasLength(asked));
        await view.refuse();
      }
      await later();
      await later();
      expect(view.sizes, hasLength(3));
      expect(view.session.resizeError, isNotNull);
      // Another size, and now it works.
      await view.sized(const Size(1440, 810));
      expect(view.sizes, hasLength(4));
      await view.say(_word('unlocked'));
      await view.refuse();
      await later();
      expect(view.session.resizeError, isNull);
      await view.say(_word('ready'));
      await later();
      expect(view.sizes, hasLength(5));
      expect([view.sizes.last['width'], view.sizes.last['height']], [1440, 810]);
      expect(view.session.closed, isFalse);
      await view.close();
    });

    testWidgets('unlocked in the size the window has: nothing is asked and '
        'the input stays', (tester) async {
      final view = _View(tester);
      await view.mount();
      await view.say(_word('locked'));
      await view.picture();
      await tester.tap(find.byType(Texture));
      await view.settle();
      expect(view.session.captured, isTrue);
      final captures = view.rig.media.captures.length;
      for (final state in ['unlocked', 'ready']) {
        await view.say(_word(state));
        await tester.pump(const Duration(seconds: 2));
        await view.settle();
      }
      expect(view.sizes, isEmpty);
      expect(view.session.captured, isTrue);
      expect(view.rig.media.captures, hasLength(captures));
      await view.close();
    });

    testWidgets('a desktop that named one monitor while it was locked is read '
        'again after it', (tester) async {
      var reads = 0;
      final list = [
        for (final locked in [true, true, false])
          _machine(locked: locked, tracks: !locked, initial: false),
      ];
      final view = _View(tester)
        ..monitors = {
          'x': 0,
          'y': 0,
          'width': 3840,
          'height': 1080,
          'monitors': [
            for (var n = 0; n < 2; n++)
              {
                'id': '$n',
                'x': n * 1920,
                'y': 0,
                'width': 1920,
                'height': 1080,
                'primary': n == 0,
                'dpi': 96,
              },
          ],
        };
      await view.mount(
        machine: _machine(locked: true, initial: false),
        refresh: () async => list[reads++],
        tracks: true,
      );
      await view.say(_word('locked'));
      await view.picture();
      Future<void> panel(Matcher all) async {
        if (find.byKey(const Key('session-command-bar')).evaluate().isEmpty) {
          await tester.tap(find.byKey(const Key('expand-session-toolbar')));
          await tester.pump();
        }
        await tester.tap(find.byKey(const Key('stream-menu-화면')));
        await tester.pump(const Duration(milliseconds: 500));
        await tester.pump();
        expect(find.byKey(const Key('stream-all-monitors')), all);
        Navigator.of(
          tester.element(find.byKey(const Key('session-screen-panel'))),
        ).pop();
        await tester.pump(const Duration(milliseconds: 500));
        await tester.pump();
      }

      final before = reads;
      await panel(findsNothing);
      await view.say(_word('unlocked'));
      await tester.pump(const Duration(seconds: 20));
      expect(reads, before, reason: 'its screens are not back yet');
      await view.say(_word('ready'));
      await tester.pump(const Duration(seconds: 1));
      await view.settle();
      expect(reads, before + 1);
      await tester.pump(const Duration(seconds: 3));
      await view.settle();
      if (reads < 3) {
        await tester.pump(const Duration(seconds: 10));
        await view.settle();
      }
      expect(reads, 3);
      await panel(findsOneWidget);
      await tester.pump(const Duration(minutes: 1));
      expect(reads, 3, reason: 'answered');
      await view.close();
    });

    for (final answer in ['satisfied late', 'refused twice', 'never']) {
      testWidgets('a window that grew while it connected to a locked Windows '
          'shows the lock screen ($answer)', (tester) async {
        final view = _View(tester)..window();
        tester.view.physicalSize = const Size(1580, 952);
        const requestId = 'bbbbbbbb-bbbb-bbbb-bbbb-bbbbbbbbbbbb',
            resizeId = 'cccccccc-cccc-cccc-cccc-cccccccccccc';
        const options = StreamOptions(audio: false);
        final socket = SessionSocket(), media = ResizeMedia();
        final pending = Completer<RemoteSession>();
        final session = RemoteSession(
          connection: BrokerConnection.fromJson(
            {
              'sessionId': _sessionId,
              'webSocketUrl':
                  'wss://fixture.invalid/api/v1/sessions/$_sessionId',
              'mode': 'stream',
              'transport': 'media-epoch-v1',
              'resizeProtocol': 'epoch-v1',
              'viewportProvisioning': true,
              'lockStreamProtocol': lockStreamProtocol,
              'options': options.toJson(),
              'initialViewportProtocol': 'epoch-v1',
              'initialViewport': {
                'protocol': 'epoch-v1',
                'sessionId': _sessionId,
                'requestId': requestId,
                'resizeId': resizeId,
                'monitor': '0',
                'width': 1580,
                'height': 952,
                'fps': 60,
                'epoch': 1,
              },
            },
            Uri.parse(_origin),
            requestedOptions: options,
            requestedLockStream: true,
            requestedInitialViewport: InitialViewport(
              width: 1580,
              height: 952,
              fps: 60,
            ),
          ),
          token: 'private-fixture-only',
          media: media,
          dialer: (_, _) async => socket,
        );
        List<Map<String, dynamic>> sizes() => [
          for (final event in socket.sent)
            if (event['type'] == 'stream.resize') event,
        ];
        await tester.pumpWidget(
          MaterialApp(
            home: RemoteView(
              machine: _machine(locked: true),
              prepareDisplaysOnEntry: true,
              initialDisplayMode: SessionDisplayMode.windowed,
              initialOptions: options,
              load: () async => throw StateError('no legacy route'),
              onConnectViewport: (_, _) => pending.future,
            ),
          ),
        );
        await tester.pump(const Duration(milliseconds: 100));
        await view.settle();
        // The window takes its real size while the request is under way.
        tester.view.physicalSize = const Size(2736, 1340);
        await view.settle();
        pending.complete(session);
        await view.settle();
        final late = answer == 'refused twice';
        if (!late) socket.incoming.add(jsonEncode(_word('locked', session: _sessionId)));
        socket.incoming.add(
          jsonEncode({
            'type': 'stream.info',
            'codec': 'h264',
            'sessionId': _sessionId,
            'requestId': requestId,
            'resizeId': resizeId,
            'epoch': 1,
            'width': 1580,
            'height': 952,
            'sourceWidth': 1580,
            'sourceHeight': 952,
            'fpsTarget': 60,
          }),
        );
        await view.settle();
        socket.incoming.add(packet()..[2] = 1);
        await tester.pump(const Duration(milliseconds: 70));
        await view.settle();
        expect(session.frameReady, isTrue);
        if (late) {
          // The size was on its way when the word came.
          await tester.pump(const Duration(milliseconds: 300));
          await view.settle();
          expect(sizes(), hasLength(1));
          socket.incoming.add(jsonEncode(_word('locked', session: _sessionId)));
          socket.incoming.add(
            jsonEncode({
              'type': 'stream.resize.failed',
              'requestId': sizes().last['requestId'],
              'unchanged': true,
              'reason': 'desktop_unavailable',
            }),
          );
          await view.settle();
        }
        final asked = sizes().length;
        // The sign-in field has to be reached, for as long as it takes.
        expect(find.byType(Texture), findsOneWidget);
        await tester.pump(const Duration(seconds: 50));
        await view.settle();
        expect(session.closed, isFalse);
        expect(find.textContaining('창 크기에 맞는 화면을 준비하지 못했어요'), findsNothing);
        await tester.tap(find.byType(Texture));
        await view.settle();
        expect(session.captured, isTrue);
        expect(sizes(), hasLength(asked));
        if (answer != 'never') {
          for (final state in ['unlocked', 'ready']) {
            socket.incoming.add(jsonEncode(_word(state, session: _sessionId)));
            await view.settle();
          }
          await tester.pump(const Duration(seconds: 1));
          await view.settle();
          expect(sizes(), hasLength(asked + 1));
          expect([sizes().last['width'], sizes().last['height']], [2736, 1340]);
          expect(session.closed, isFalse);
        }
        await tester.pumpWidget(const SizedBox());
        unawaited(session.close());
        await tester.pump(const Duration(seconds: 3));
        unawaited(media.events.close());
      });
    }

    testWidgets('모든 모니터 of a PC that is locked now starts with one output '
        'in full screen', (tester) async {
      final view = _View(tester)..window();
      final remembered = <SessionDisplayMode>[];
      var singles = 0;
      await tester.pumpWidget(
        MaterialApp(
          home: RemoteView(
            machine: _machine(tracks: true),
            prepareDisplaysOnEntry: true,
            initialDisplayMode: SessionDisplayMode.allMonitors,
            initialOptions: const StreamOptions(),
            onDisplayMode: remembered.add,
            load: () async => throw StateError('no legacy route'),
            onRefreshDesktop: () async => _machine(locked: true),
            onConfigureDisplays: (_) async =>
                throw StateError('a locked Windows keeps its one monitor'),
            onConnectTracks: (_, _) async =>
                throw StateError('two outputs are refused there'),
            onConnectViewport: (viewport, _) async {
              singles++;
              throw const BrokerException('network_error');
            },
          ),
        ),
      );
      await tester.pump(const Duration(milliseconds: 100));
      await view.settle();
      await tester.pump(const Duration(seconds: 1));
      await view.settle();
      expect(singles, 1);
      expect(view.order, contains('fullscreen'));
      expect(view.order, isNot(contains('allMonitors')));
      expect(remembered, isEmpty);
      await tester.pumpWidget(const SizedBox());
      await tester.pump(const Duration(seconds: 1));
    });
  });

  test('the wait for two outputs does not outwait a lock', () async {
    final locked = _machine(locked: true);
    final value = await waitForStreamDisplayControl(
      locked,
      refresh: () async => locked,
      current: () => true,
      independentTracks: true,
    );
    expect(value.windowsLocked, isTrue);
  });
}
