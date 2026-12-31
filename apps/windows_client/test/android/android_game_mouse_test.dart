// 마우스 잠금 (formerly 게임 마우스) on Android: what the app asks the broker, the dock's toggle (off
// at every connection, disabled without a mouse), its dialog, the hand-over by
// a mouse click (never a finger), Back, capture loss and the release key, the
// cursor in the video, the virtual USB mouse over usb-v1 and the native
// moveRelative path. The shared RemoteSession with a fake relay socket, the
// Android media fake and a recorded pointer capture: no phone, mouse, VM or
// game, and nothing here says a game works.
// At the end the same view in a session with pointer-hold-v1, where there is
// no 마우스 잠금: the Host's word alone takes Android's pointer and gives it
// back (lib/android/android_held_mouse.dart).
import 'dart:async';
import 'dart:convert';
import 'dart:io' show HttpClientRequest, HttpHeaders;
import 'dart:ui'
    show DisplayFeature, DisplayFeatureState, DisplayFeatureType;

import 'package:flutter/gestures.dart';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_app.dart'
    show androidBrokerApi;
import 'package:multitap_client/android/android_application.dart';
import 'package:multitap_client/android/android_cursor.dart';
import 'package:multitap_client/android/android_game_mouse.dart';
import 'package:multitap_client/android/android_held_mouse.dart';
import 'package:multitap_client/android/android_remote.dart';
import 'package:multitap_client/android/android_session_keepalive.dart';
import 'package:multitap_client/android/android_store.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/relative_mouse.dart';
import 'package:multitap_client/data/remote_session.dart';
import 'package:multitap_client/data/usb_game_mouse.dart';
import 'package:multitap_client/data/usb_redirection.dart';
import 'package:multitap_client/models/stream_options.dart';
import 'package:multitap_client/ui/app_theme.dart';

import '../power_api_test.dart'
    show ApiClient, ApiHeaders, ApiRequest, ApiResponse;
import '../remote_session_test.dart' show SessionSocket;
import '../usb_redirection_test.dart' show FakeBackend, FakeSocket;
import 'android_session_contract_test.dart' show AndroidNativeFake;

const _sessionUrl = 'wss://fixture.invalid/api/v1/sessions/android-session';

/// The session menu's 설정 row where 설정 has the 마우스 잠금 row.
const _settingsWithLock = '설정 · 화질, 마우스 잠금, 입력 방식, 사용안내';

// The app's broker client reads each answer's request ID (diagnostics on).
class _Headers extends ApiHeaders {
  @override
  String? value(String name) => null;
}

class _Response extends ApiResponse {
  _Response(super.statusCode, super.value);
  @override
  final HttpHeaders headers = _Headers();
}

class _Client extends ApiClient {
  @override
  Future<HttpClientRequest> openUrl(String method, Uri uri) async {
    final (status, value) = responses.removeAt(0);
    final request = ApiRequest(method, uri, _Response(status, value));
    requests.add(request);
    return request;
  }
}

/// MainActivity's pointer capture (AndroidGameMouse.kt), recorded.
class _Capture implements MousePresenceNative {
  final calls = <String>[];
  final pins = <bool>[], conceals = <bool>[];
  bool accept = true, usb = false, mouse = true;
  void Function(String)? _listener;
  void Function(bool)? _onMouse;

  int get engages => calls.where((call) => call == 'engage').length;
  int get releases => calls.where((call) => call == 'release').length;

  @override
  Future<RelativeMousePath?> engage(
    Rect? picture, {
    bool pin = false,
    bool conceal = false,
  }) async {
    calls.add('engage');
    pins.add(pin);
    conceals.add(conceal);
    return !accept
        ? null
        : usb
        ? RelativeMousePath.usb
        : RelativeMousePath.injected;
  }

  @override
  Future<bool> hold(Rect picture) async => false;
  @override
  Future<bool> stand(Rect picture, PointerStanding word) async => false;
  @override
  Future<void> release() async => calls.add('release');
  @override
  Future<void> armKey(bool armed) async => calls.add('key:$armed');
  @override
  void listen(void Function(String event) onEvent) => _listener = onEvent;
  @override
  void dispose() {}
  @override
  Future<bool> mousePresent() async => mouse;
  @override
  set onMouse(void Function(bool present)? callback) => _onMouse = callback;

  /// Android ended capture itself, or the release key.
  void emit(String event) => _listener?.call(event);

  /// A mouse came, or the last one left.
  void plug(bool present) {
    mouse = present;
    _onMouse?.call(present);
  }
}

/// AndroidGameMouse.kt's side of the virtual USB mouse.
class _UsbNative implements UsbGameMouseNative {
  void Function()? confirmed;
  final devices = <int>[];
  @override
  Future<void> attached(int device) async => devices.add(device);
  @override
  Future<void> detached() async {}
  @override
  Future<String> frame(Uint8List bytes) async => 'ok';
  @override
  void listen({
    required void Function(Uint8List frame) send,
    required void Function() confirmed,
  }) => this.confirmed = confirmed;
  @override
  void dispose() {}
}

/// MainActivity's pointer capture for a session with pointer-hold-v1
/// (AndroidGameMouse.kt, "multitap/held-mouse"), recorded.
class _Held implements HeldMouseNative {
  final calls = <String>[];
  HeldMouseAnswer answer = HeldMouseAnswer.taken;

  /// Android has not answered yet: the answer waits for this.
  Completer<void>? gate;
  void Function(int)? _onButtons;
  void Function(String)? _onLost;

  int get takes => calls.where((call) => call == 'take').length;
  int get letGos => calls.where((call) => call == 'letGo').length;

  @override
  Future<HeldMouseAnswer> take() async {
    calls.add('take');
    final wait = gate;
    if (wait != null) await wait.future;
    return answer;
  }

  @override
  Future<void> letGo([Offset? at]) async {
    calls.add('letGo');
    places.add(at);
  }

  /// Where the pointer goes on, for every time it was given back.
  final places = <Offset?>[];

  /// pointer-keep-v1: what was last asked, and every word of it.
  final keeps = <Rect?>[];
  @override
  Future<void> keep(Rect? inside) async => keeps.add(inside);
  @override
  set onButtons(void Function(int mask)? callback) => _onButtons = callback;
  @override
  set onLost(void Function(String reason)? callback) => _onLost = callback;
  @override
  void dispose() {}

  /// The captured mouse's buttons, as AndroidGameMouse.kt says them.
  void buttons(int mask) => _onButtons?.call(mask);

  /// Android took the pointer back, or the touchpad cannot be read.
  void lost(String reason) => _onLost?.call(reason);
}

class _Harness {
  final capture = _Capture();
  final held = _Held();
  final usbNative = _UsbNative();
  final sockets = <SessionSocket>[];
  final usbSockets = <FakeSocket>[];
  final steps = <(int, bool, int)>[];
  late RemoteSession session;
  late AndroidNativeFake native;
  int connects = 0;
  SessionSocket get socket => sockets.last;
  FakeSocket get usbSocket => usbSockets.last;

  /// The view's connection steps of the held pointer (38 asked, 39 the
  /// Host's word, 40 Android's answer), without the app's lifecycle state in
  /// the hundreds of the reason.
  List<(int, bool, int)> get heldSteps => [
    for (final (stage, ok, reason) in steps)
      if (stage >= 38 && stage <= 40) (stage, ok, reason % 100),
  ];

  List<Map<String, dynamic>> get buttons => [
    for (final e in inputs)
      if (e['event'] == 'button') e,
  ];

  List<Map<String, dynamic>> get inputs => [
    for (final socket in sockets)
      for (final m in socket.sent)
        if (m['type'] == 'input') m,
  ];

  /// The `on` of every cursor.compose (or cursor.echo) sent, in order.
  List<bool> sent(String type) => [
    for (final socket in sockets)
      for (final m in socket.sent)
        if (m['type'] == type) m['on'] as bool,
  ];
}

Future<_Harness> _open(
  WidgetTester tester, {
  bool relative = true,
  bool compose = false,
  bool echo = false,
  bool usb = false,
  bool mouse = true,
  // pointer-hold-v1 granted (it is never granted without the cursor in the
  // video).
  bool hold = false,
  bool resume = false,
  AndroidTouchMode touch = AndroidTouchMode.trackpad,
}) async {
  tester.view.physicalSize = const Size(1080, 2400);
  tester.view.devicePixelRatio = 3;
  addTearDown(tester.view.reset);
  final h = _Harness()..capture.mouse = mouse;
  h.native = AndroidNativeFake()..install();
  addTearDown(AndroidNativeFake.uninstall);
  await tester.pumpWidget(
    MaterialApp(
      theme: buildAppTheme(brightness: Brightness.dark),
      home: AndroidRemoteView(
        name: 'TESTER',
        token: 'not-persisted',
        options: const StreamOptions(),
        density: () async => null,
        settings: AndroidSessionSettings(
          helpSeen: true,
          touch: touch,
          screens: const {
            AndroidDeviceClass.phone: AndroidScreenChoice(
              resolution: AndroidResolution.device,
            ),
          },
        ),
        load: (options, authorized, scale) async {
          h.connects++;
          return BrokerConnection(
            reservation: BrokerSessionReservation(() async {}),
            sessionId: 'android-session',
            webSocketUrl: Uri.parse(_sessionUrl),
            cursor: true,
            relativeMouse: relative,
            cursorEcho: echo,
            cursorCompose: compose || hold,
            pointerHold: hold,
            sessionResume: resume,
            usbWebSocketUrl: usb ? Uri.parse('$_sessionUrl/usb') : null,
          );
        },
        onConnectStep: (stage, ok, reason) => h.steps.add((stage, ok, reason)),
        sessionFactory: (connection, media, statsSink) {
          return h.session = RemoteSession(
            connection: connection,
            token: 'not-persisted',
            media: media,
            statsSink: statsSink,
            dialer: (_, _) async {
              final socket = SessionSocket();
              h.sockets.add(socket);
              return socket;
            },
            usbFactory: (connection, token) => UsbSession(
              url: connection.usbWebSocketUrl!,
              token: token,
              sessionId: connection.sessionId,
              backend: FakeBackend()..devices = [],
              dialer: (_, _) async {
                final socket = FakeSocket();
                h.usbSockets.add(socket);
                return socket;
              },
            ),
          );
        },
        pictureBuilder: (_) => const ColoredBox(color: Color(0xFF2B4C6F)),
        relativeMouseNative: h.capture,
        heldMouseNative: h.held,
        usbGameMouseNative: h.usbNative,
      ),
    ),
  );
  await _frame(tester, h);
  return h;
}

/// The relay announces the picture and one key frame arrives.
Future<void> _frame(WidgetTester tester, _Harness h) async {
  for (var i = 0; i < 4; i++) {
    await tester.pump(const Duration(milliseconds: 20));
  }
  h.socket.incoming.add(
    jsonEncode({
      'type': 'stream.info',
      'codec': 'h264',
      'width': 1280,
      'height': 720,
      'sourceWidth': 1280,
      'sourceHeight': 720,
    }),
  );
  await tester.pump(const Duration(milliseconds: 20));
  final key = Uint8List(17)
    ..[0] = 1
    ..[1] = 1
    ..setAll(12, [0, 0, 0, 1, 0x65]);
  h.socket.incoming.add(key);
  for (var i = 0; i < 6; i++) {
    await tester.pump(const Duration(milliseconds: 40));
  }
  expect(find.byKey(const Key('android-remote-surface')), findsOneWidget);
}

Future<void> _settle(WidgetTester tester) async {
  for (var i = 0; i < 8; i++) {
    await tester.pump(const Duration(milliseconds: 20));
  }
}

/// The session menu's 설정 panel (the amber bubble opens the menu, its 설정
/// row the panel): where 마우스 잠금 is, as on the PC. Stays where it is when
/// the panel is already open.
Future<void> _openMore(WidgetTester tester) async {
  if (find.byKey(const Key('android-more-panel')).evaluate().isNotEmpty) {
    return;
  }
  if (find.byKey(const Key('session-command-bar')).evaluate().isEmpty) {
    await tester.tap(find.byKey(const Key('expand-session-toolbar')));
    await tester.pumpAndSettle();
  }
  await tester.tap(find.byKey(const Key('android-session-more')));
  await _settle(tester);
  expect(find.byKey(const Key('android-more-panel')), findsOneWidget);
}

/// The 설정 panel, then its 마우스 잠금 row.
Future<void> _tapTile(WidgetTester tester) async {
  await _openMore(tester);
  await tester.tap(find.byKey(const Key('android-session-game-mouse')));
  await _settle(tester);
}

/// 마우스 잠금 on, and 확인 in its dialog: the mouse goes to the VM.
Future<void> _turnOn(WidgetTester tester, _Harness h) async {
  await _tapTile(tester);
  expect(find.byKey(const Key('game-mouse-dialog')), findsOneWidget);
  await tester.tap(find.byKey(const Key('game-mouse-dialog-ok')));
  await _settle(tester);
}

Future<void> _back(WidgetTester tester) async {
  await tester.binding.handlePopRoute();
  await _settle(tester);
}

Offset _picture(WidgetTester tester) =>
    tester.getCenter(find.byKey(const Key('android-remote-surface')));

Future<void> _mouseClick(WidgetTester tester) async {
  final mouse = await tester.createGesture(kind: PointerDeviceKind.mouse);
  await mouse.addPointer(location: _picture(tester));
  await mouse.down(_picture(tester));
  await _settle(tester);
  await mouse.up();
  await _settle(tester);
  await mouse.removePointer();
}

/// The 설정 panel's 마우스 잠금 row is on: its switch is on and the line under
/// its name says how to turn it off. Opens the menu and the panel, which
/// takes the mouse back like any menu use.
Future<bool> _tileOn(WidgetTester tester) async {
  await _openMore(tester);
  final tile = find.byKey(const Key('android-session-game-mouse'));
  expect(tile, findsOneWidget);
  final on = find
      .descendant(of: tile, matching: find.text('뒤로 가기로 풀어요'))
      .evaluate()
      .isNotEmpty;
  expect(
    find.descendant(of: tile, matching: find.text('데스크톱 안에 잠가요')),
    on ? findsNothing : findsOneWidget,
  );
  // The row is a switch row, as in the Windows 설정 panel: the switch says
  // the same.
  expect(
    tester
        .widget<Switch>(
          find.descendant(of: tile, matching: find.byType(Switch)),
        )
        .value,
    on,
  );
  return on;
}

Future<void> _close(WidgetTester tester) async {
  await tester.pumpWidget(const SizedBox.shrink());
  await tester.pump(const Duration(seconds: 1));
}

/// The Host's word on the desktop's pointer (pointer-hold-v1): whether its
/// USB mouse carries it and whether the application takes movement.
Future<void> _word(
  WidgetTester tester,
  _Harness h, {
  required bool movement,
  bool device = true,
}) async {
  h.socket.incoming.add(
    jsonEncode({
      'type': 'pointer.held',
      'device': device,
      'movement': movement,
      'x': .5,
      'y': .5,
      'left': 0,
      'top': 0,
      'right': 1,
      'bottom': 1,
    }),
  );
  await _settle(tester);
}

/// A game hides its cursor and takes movement, and the mouse goes on moving
/// while the Host's word stands: what the pointer is taken for. (On the word
/// alone nothing is taken: an application that only hides its cursor while it
/// is typed in shows it again at the mouse's first movement.)
Future<void> _game(WidgetTester tester, _Harness h, TestGesture mouse) async {
  final before = h.held.takes;
  await _word(tester, h, movement: true);
  expect(h.held.takes, before, reason: 'not on the word alone');
  await mouse.moveBy(const Offset(1, 0));
  await tester.pump(
    AndroidHeldMouse.settle - const Duration(milliseconds: 1),
  );
  expect(h.held.takes, before, reason: 'the word may not stand');
  await tester.pump(const Duration(milliseconds: 1));
  await _settle(tester);
}

/// A mouse over the picture with no button down: its first event there.
Future<TestGesture> _hover(
  WidgetTester tester, {
  int buttons = kPrimaryMouseButton,
}) async {
  final mouse = await tester.createGesture(
    kind: PointerDeviceKind.mouse,
    buttons: buttons,
  );
  await mouse.addPointer(location: _picture(tester));
  addTearDown(mouse.removePointer);
  await mouse.moveTo(_picture(tester) + const Offset(8, 0));
  await _settle(tester);
  return mouse;
}

/// What AndroidGameMouse.kt sends through the media's input channel while
/// the app has Android's pointer.
void _nativeInput(
  WidgetTester tester,
  _Harness h,
  Map<String, Object> event,
) {
  tester.binding.channelBuffers.push(
    'multitap/remote/input',
    const StandardMethodCodec().encodeSuccessEnvelope({
      ...event,
      'lease': h.native.lease,
    }),
    (_) {},
  );
}

/// Back until the session menu is folded again, and no further.
Future<void> _foldMenu(WidgetTester tester) async {
  for (var i = 0; i < 4; i++) {
    if (find.byKey(const Key('android-more-panel')).evaluate().isEmpty &&
        find.byKey(const Key('session-command-bar')).evaluate().isEmpty) {
      break;
    }
    await _back(tester);
    await _settle(tester);
  }
  expect(find.byKey(const Key('session-command-bar')), findsNothing);
  expect(find.text('연결을 끊을까요?'), findsNothing);
}

/// A button of the captured mouse: no place goes with it.
Map<String, dynamic> _bare(String button, bool down) => {
  'type': 'input',
  'event': 'button',
  'button': button,
  'down': down,
};

void main() {
  TestWidgetsFlutterBinding.ensureInitialized();
  const pen = MethodChannel('multitap/pen-input');
  setUp(() {
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(pen, (_) async => null);
    messenger.setMockMethodCallHandler(
      AndroidSessionKeepalive.channel,
      (call) async => call.method == 'start' ? 'started' : true,
    );
  });
  tearDown(() {
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(pen, null);
    messenger.setMockMethodCallHandler(AndroidSessionKeepalive.channel, null);
  });

  test('Android asks for relative-mouse-v1, the cursor in the video and '
      'usb-v1 where the Host shows them', () async {
    final client = _Client()
      ..responses.addAll([
        (
          200,
          {
            'desktops': [
              {
                'id': 'pve-149',
                'name': 'TESTER',
                'kind': 'vm',
                'description': '',
                'os': 'Windows',
                'status': 'ready',
                'canConnect': true,
                'host': {
                  'connected': true,
                  'capabilities': {
                    'service': true,
                    'streaming': true,
                    'cursorProtocol': 'cursor-v1',
                    'relativeMouseProtocol': 'relative-mouse-v1',
                    'cursorEchoProtocol': 'cursor-echo-v1',
                    'cursorComposeProtocol': 'cursor-compose-v1',
                    'usbProtocol': 'usb-v1',
                  },
                },
              },
            ],
          },
        ),
        (
          200,
          {
            'sessionId': 'android-session',
            'webSocketUrl': _sessionUrl,
            'mode': 'stream',
            'options': const StreamOptions().toJson(),
            'cursorProtocol': 'cursor-v1',
            'relativeMouseProtocol': 'relative-mouse-v1',
            'cursorComposeProtocol': 'cursor-compose-v1',
            'usbProtocol': 'usb-v1',
            'usbWebSocketUrl': '$_sessionUrl/usb',
          },
        ),
      ]);
    final api = androidBrokerApi(
      Uri.parse('https://fixture.invalid'),
      diagnosticsVersion: () => null,
      client: client,
    );
    await api.desktops('fixture');
    final connection = await api.connect('fixture', 'pve-149');
    final body =
        jsonDecode(
              client.requests
                  .singleWhere((r) => r.uri.path.endsWith('/connect'))
                  .body
                  .toString(),
            )
            as Map;
    expect(body['relativeMouseProtocol'], 'relative-mouse-v1');
    expect(body['cursorComposeProtocol'], 'cursor-compose-v1');
    expect(body['cursorEchoProtocol'], 'cursor-echo-v1');
    expect(body['usbProtocol'], 'usb-v1');
    expect(connection.relativeMouse, isTrue);
    expect(connection.cursorCompose, isTrue);
    expect(connection.usbWebSocketUrl, Uri.parse('$_sessionUrl/usb'));
    api.close();
  });

  test('Android asks for pointer-hold-v1 where the Host shows it; the '
      'connection has it only where the server gave it', () async {
    // What decides between the mouse that needs nothing turned on and the
    // 마우스 잠금 row: the server's answer, never a guess.
    for (final granted in [true, false]) {
      final client = _Client()
        ..responses.addAll([
          (
            200,
            {
              'desktops': [
                {
                  'id': 'pve-149',
                  'name': 'TESTER',
                  'kind': 'vm',
                  'description': '',
                  'os': 'Windows',
                  'status': 'ready',
                  'canConnect': true,
                  'host': {
                    'connected': true,
                    'capabilities': {
                      'service': true,
                      'streaming': true,
                      'cursorProtocol': 'cursor-v1',
                      'relativeMouseProtocol': 'relative-mouse-v1',
                      'cursorComposeProtocol': 'cursor-compose-v1',
                      'pointerHoldProtocol': 'pointer-hold-v1',
                    },
                  },
                },
              ],
            },
          ),
          (
            200,
            {
              'sessionId': 'android-session',
              'webSocketUrl': _sessionUrl,
              'mode': 'stream',
              'options': const StreamOptions().toJson(),
              'cursorProtocol': 'cursor-v1',
              'relativeMouseProtocol': 'relative-mouse-v1',
              'cursorComposeProtocol': 'cursor-compose-v1',
              if (granted) 'pointerHoldProtocol': 'pointer-hold-v1',
            },
          ),
        ]);
      final api = androidBrokerApi(
        Uri.parse('https://fixture.invalid'),
        diagnosticsVersion: () => null,
        client: client,
      );
      await api.desktops('fixture');
      final connection = await api.connect('fixture', 'pve-149');
      final body =
          jsonDecode(
                client.requests
                    .singleWhere((r) => r.uri.path.endsWith('/connect'))
                    .body
                    .toString(),
              )
              as Map;
      expect(body['pointerHoldProtocol'], 'pointer-hold-v1');
      expect(connection.pointerHold, granted);
      expect(connection.cursorCompose, isTrue);
      api.close();
    }
  });

  test('usb-v1 on Android offers none of this device\'s USB devices', () async {
    final usb = androidUsbSession(
      BrokerConnection(
        sessionId: 'android-session',
        webSocketUrl: Uri.parse(_sessionUrl),
        usbWebSocketUrl: Uri.parse('$_sessionUrl/usb'),
      ),
      'not-persisted',
    );
    expect(usb.url, Uri.parse('$_sessionUrl/usb'));
    expect(
      (await usb.backend.environment()).driver,
      UsbDriverState.unsupported,
    );
    expect(await usb.backend.list(), isEmpty);
    await usb.close();
  });

  testWidgets('Without a mouse the tile says why; with one it turns on with '
      'its dialog; not offered without the grant', (tester) async {
    final h = await _open(tester, mouse: false);
    await _tapTile(tester);
    expect(find.byKey(const Key('game-mouse-dialog')), findsNothing);
    expect(find.byTooltip('마우스 잠금 · 마우스 연결 필요'), findsOneWidget);
    // Nothing ran: the 설정 panel is still there, its switch off.
    expect(find.byKey(const Key('android-more-panel')), findsOneWidget);
    expect(await _tileOn(tester), isFalse);
    expect(h.capture.engages, 0);
    // A mouse arrives (USB, Bluetooth, DeX): the tile works.
    h.capture.plug(true);
    await _settle(tester);
    await _tapTile(tester);
    expect(find.byKey(const Key('game-mouse-dialog')), findsOneWidget);
    expect(find.text('마우스 잠금'), findsWidgets);
    expect(
      find.text('확인을 누르면 마우스를 데스크톱 안에 잠가요.\n뒤로 가기를 누르면 풀려요.'),
      findsOneWidget,
    );
    await tester.tap(find.byKey(const Key('game-mouse-dialog-ok')));
    await _settle(tester);
    expect(h.capture.engages, 1);
    await _close(tester);

    // An older Host or broker: no relative-mouse-v1, no entry.
    await _open(tester, relative: false);
    await tester.tap(find.byKey(const Key('expand-session-toolbar')));
    await tester.pumpAndSettle();
    expect(find.byKey(const Key('android-session-screen')), findsOneWidget);
    expect(find.byKey(const Key('android-session-game-mouse')), findsNothing);
    // Nor in the 설정 panel, beside 화질.
    await _openMore(tester);
    expect(find.byKey(const Key('android-session-settings')), findsOneWidget);
    expect(find.byKey(const Key('android-session-game-mouse')), findsNothing);
    await _close(tester);
  });

  testWidgets(
    'Hardware cursor stays legible in direct touch mode with a mouse attached',
    (tester) async {
      final h = await _open(
        tester,
        mouse: false,
        touch: AndroidTouchMode.direct,
      );
      try {
        double minimum() => tester
            .widget<AndroidCursorOverlay>(find.byType(AndroidCursorOverlay))
            .minimumScale;
        expect(minimum(), 0);
        h.capture.plug(true);
        await _settle(tester);
        expect(minimum(), .7);
        h.capture.plug(false);
        await _settle(tester);
        expect(minimum(), 0);
      } finally {
        await _close(tester);
      }
    },
  );

  testWidgets(
    'Hardware cursor releases a drag once on unplug and accepts the next device',
    (tester) async {
      final h = await _open(tester);
      try {
        final mouse = await tester.createGesture(
          kind: PointerDeviceKind.mouse,
          pointer: 707,
        );
        final at = _picture(tester);
        await mouse.down(at);
        await mouse.moveBy(const Offset(40, 0));
        await _settle(tester);
        List<bool> buttons() => [
          for (final e in h.inputs)
            if (e['event'] == 'button') e['down'] as bool,
        ];
        expect(buttons(), [true]);
        final last = h.inputs.last;
        h.capture.plug(false);
        await _settle(tester);
        expect(buttons(), [true, false]);
        expect(h.inputs.last['x'], last['x']);
        expect(h.inputs.last['y'], last['y']);
        h.capture.plug(true);
        await _settle(tester);
        await mouse.up();
        await mouse.removePointer();
        await _mouseClick(tester);
        expect(buttons(), [true, false, true, false]);
      } finally {
        await _close(tester);
      }
    },
  );

  testWidgets('확인 hands the mouse over with the cursor in the video; Back '
      'takes it back and nothing else', (tester) async {
    final h = await _open(tester, compose: true, echo: true);
    expect(find.byKey(const Key('android-remote-cursor')), findsOneWidget);
    await _turnOn(tester, h);
    expect(h.capture.engages, 1);
    expect(h.capture.conceals, [true], reason: 'compose wins over the echo');
    expect(h.sent('cursor.compose'), [true]);
    expect(h.sent('cursor.echo'), isEmpty);
    expect(h.capture.calls, contains('key:true'));
    expect(
      find.textContaining('마우스 잠금 켬 · 뒤로 가기로 풀기'),
      findsOneWidget,
    );
    // The Host draws the VM's cursor into the video: none here.
    expect(find.byKey(const Key('android-remote-cursor')), findsNothing);

    await _back(tester);
    expect(h.capture.releases, 1);
    expect(h.sent('cursor.compose'), [true, false]);
    expect(find.text('연결을 끊을까요?'), findsNothing);
    expect(find.byKey(const Key('android-remote-cursor')), findsOneWidget);
    // The option stays on: the next mouse click hands it over again.
    await _mouseClick(tester);
    expect(h.capture.engages, 2);
    // Back with nothing held is Back again.
    await _back(tester);
    await _back(tester);
    expect(find.text('연결을 끊을까요?'), findsOneWidget);
    await tester.tap(find.text('취소'));
    await _settle(tester);
    await _close(tester);
  });

  testWidgets('A mouse click hands it over and is used up; a finger never '
      'does, and takes the mouse back', (tester) async {
    final h = await _open(tester);
    await _turnOn(tester, h);
    await _back(tester);
    expect(h.capture.engages, 1);
    final before = h.inputs.where((e) => e['event'] == 'button').length;
    await _mouseClick(tester);
    expect(h.capture.engages, 2);
    expect(h.capture.pins.last, isFalse);
    expect(h.capture.conceals.last, isFalse);
    expect(
      h.inputs.where((e) => e['event'] == 'button').length,
      before,
      reason: 'the click that hands the mouse over never reaches the VM',
    );
    // A finger on the picture takes it back and is ordinary touch input.
    await tester.tapAt(_picture(tester));
    await _settle(tester);
    expect(h.capture.releases, 2);
    await tester.tapAt(_picture(tester));
    await tester.pump(const Duration(milliseconds: 500));
    await _settle(tester);
    expect(h.capture.engages, 2, reason: 'a finger never hands it over');
    await _close(tester);
  });

  testWidgets('With 마우스 잠금 on a touchpad press is a click, a mouse press '
      'hands it over', (tester) async {
    addTearDown(() => AndroidApplication.touchpad = false);
    final h = await _open(tester);
    await _turnOn(tester, h);
    await _back(tester);
    expect(h.capture.engages, 1);
    List<bool> buttons() => [
      for (final e in h.inputs)
        if (e['event'] == 'button') e['down'] as bool,
    ];
    expect(buttons(), isEmpty);
    // Its events are a mouse's: only MainActivity's notice tells them apart.
    AndroidApplication.touchpad = true;
    await _mouseClick(tester);
    expect(h.capture.engages, 1, reason: 'a locked touchpad moves nothing');
    expect(buttons(), [true, false]);
    AndroidApplication.touchpad = false;
    await _mouseClick(tester);
    expect(h.capture.engages, 2);
    expect(buttons(), [true, false]);
    await _close(tester);
  });

  testWidgets('Android taking capture back, the release key and the last '
      'mouse leaving', (tester) async {
    final h = await _open(tester, compose: true);
    await _turnOn(tester, h);
    expect(h.sent('cursor.compose'), [true]);
    // The app left the front or another window took focus.
    h.capture.emit('focus');
    await _settle(tester);
    expect(h.sent('cursor.compose'), [true, false]);
    expect(h.capture.releases, 0, reason: 'native already let go');
    // Ctrl+Alt+Shift+Z hands it over again, and back.
    h.capture.emit('toggle');
    await _settle(tester);
    expect(h.capture.engages, 2);
    h.capture.emit('toggle');
    await _settle(tester);
    expect(h.capture.releases, 1);
    h.capture.emit('toggle');
    await _settle(tester);
    expect(h.capture.engages, 3);
    // The last mouse left: released, and the option goes off.
    h.capture.plug(false);
    await _settle(tester);
    expect(h.capture.releases, 2);
    expect(h.sent('cursor.compose').last, isFalse);
    expect(h.capture.calls.skip(h.capture.calls.length - 2), [
      'key:false',
      'release',
    ]);
    expect(await _tileOn(tester), isFalse);
    expect(find.byTooltip('마우스 잠금 · 마우스 연결 필요'), findsOneWidget);
    await _close(tester);
  });

  testWidgets('Every connection starts with it off, a reconnect included', (
    tester,
  ) async {
    final h = await _open(tester);
    await _turnOn(tester, h);
    expect(h.capture.engages, 1);
    // The relay socket ends without a reason: a quiet reconnect.
    unawaited(h.socket.incoming.close());
    await tester.pump(const Duration(milliseconds: 50));
    expect(h.capture.releases, 1);
    await tester.pump(const Duration(seconds: 1));
    await tester.pump(const Duration(milliseconds: 100));
    expect(h.connects, 2);
    await _frame(tester, h);
    expect(await _tileOn(tester), isFalse);
    await _mouseClick(tester);
    expect(h.capture.engages, 1, reason: 'off: a click is a click');
    await _close(tester);
  });

  testWidgets('The virtual USB mouse is attached while it is on and the '
      'hand-over waits for it', (tester) async {
    final h = await _open(tester, usb: true);
    h.capture.usb = true;
    h.usbSocket.emit({
      'type': 'usb.ready',
      'sessionId': 'android-session',
      'protocol': 'usb-v1',
      'limits': {
        'maxUrbBytes': 262144,
        'windowBytes': 1048576,
        'maxInFlight': 32,
        'maxDevices': 4,
        'maxAttaches': 64,
        'descriptorBytes': 4096,
      },
    });
    h.usbSocket.emit({'type': 'usb.status', 'state': 'ready'});
    await _settle(tester);
    expect(h.usbSocket.texts.where((t) => t['type'] == 'usb.attach'), isEmpty);
    await _tapTile(tester);
    final attach = h.usbSocket.texts.singleWhere(
      (t) => t['type'] == 'usb.attach',
    );
    expect(base64Decode(attach['descriptors'] as String), gameMouseDescriptors);
    await tester.tap(find.byKey(const Key('game-mouse-dialog-ok')));
    await _settle(tester);
    expect(h.capture.engages, 0, reason: 'waits while the VM takes the mouse');
    // The wait is said on the picture; nothing moved there before.
    const waiting = Key('android-game-mouse-waiting');
    expect(find.byKey(waiting), findsOneWidget);
    expect(
      find.descendant(
        of: find.byKey(waiting),
        matching: find.text('마우스를 데스크톱에 연결하는 중이에요'),
      ),
      findsOneWidget,
    );
    expect(
      find.descendant(
        of: find.byKey(waiting),
        matching: find.byType(CircularProgressIndicator),
      ),
      findsOneWidget,
    );
    h.usbSocket.emit({'type': 'usb.attached', 'device': attach['device']});
    await _settle(tester);
    expect(h.usbNative.devices, [attach['device']]);
    h.usbNative.confirmed!();
    await tester.pump(const Duration(milliseconds: 200));
    await _settle(tester);
    expect(h.capture.engages, 1);
    expect(find.byKey(waiting), findsNothing);
    expect(find.textContaining('롤 같은 일부 게임에서는'), findsNothing);
    // Off: the VM keeps the idle mouse for the next lock (each attach
    // counts against the channel's 64); nothing feeds it without capture.
    await _back(tester);
    await _tapTile(tester);
    expect(h.usbSocket.texts.where((t) => t['type'] == 'usb.detach'), isEmpty);
    expect(h.usbNative.devices, [attach['device']]);
    // On again: the same device, with no wait for the VM to take another.
    await _turnOn(tester, h);
    expect(
      h.usbSocket.texts.where((t) => t['type'] == 'usb.attach'),
      hasLength(1),
    );
    expect(h.capture.engages, 2);
    expect(find.byKey(waiting), findsNothing);
    await _close(tester);
  });

  testWidgets('Without the virtual USB mouse: moveRelative from the native '
      'side reaches the VM, and the hand-over says some games may refuse it '
      'once', (tester) async {
    final h = await _open(tester);
    await _turnOn(tester, h);
    expect(find.textContaining('롤 같은 일부 게임에서는 안 움직일 수 있어요'),
        findsOneWidget);
    // AndroidGameMouse.kt sends through the media's input channel.
    for (final event in [
      {'type': 'input', 'event': 'moveRelative', 'dx': 5, 'dy': -3},
      {'type': 'input', 'event': 'button', 'button': 'x1', 'down': true},
      {'type': 'input', 'event': 'wheel', 'delta': -120},
    ]) {
      tester.binding.channelBuffers.push(
        'multitap/remote/input',
        const StandardMethodCodec().encodeSuccessEnvelope({
          ...event,
          'lease': h.native.lease,
        }),
        (_) {},
      );
    }
    await _settle(tester);
    expect(h.inputs.skip(h.inputs.length - 3), [
      {'type': 'input', 'event': 'moveRelative', 'dx': 5, 'dy': -3},
      {'type': 'input', 'event': 'button', 'button': 'x1', 'down': true},
      {'type': 'input', 'event': 'wheel', 'delta': -120},
    ]);
    await _back(tester);
    await _mouseClick(tester);
    expect(h.capture.engages, 2);
    expect(find.textContaining('롤 같은 일부 게임에서는'), findsNothing);
    expect(find.textContaining('마우스 잠금 켬'), findsOneWidget);
    // A session without pointer-hold-v1 asks the Host for nothing of it and
    // never takes the pointer by itself.
    expect(h.sent('pointer.hold'), isEmpty);
    expect(h.held.calls, isEmpty);
    expect(h.heldSteps, isEmpty);
    await _close(tester);
  });

  // --- pointer-hold-v1: nothing to turn on, the Host's word decides ---------
  //
  // The session has the grant (hold: true). MainActivity's capture is
  // recorded (_Held): what Android itself does around a capture (the cancel
  // of a press, the press given again) is played as Android does it, and only
  // a real device shows whether it does.

  testWidgets('pointer-hold-v1: no 마우스 잠금 row and no key for it; the Host '
      'is asked to hold the pointer once, at the mouse\'s first event, never '
      'by a finger', (tester) async {
    final h = await _open(tester, hold: true);
    expect(h.session.pointerHold, isTrue);
    await tester.tapAt(_picture(tester));
    await tester.pump(const Duration(milliseconds: 500));
    await _settle(tester);
    expect(h.sent('pointer.hold'), isEmpty, reason: 'a finger asks nothing');
    // 설정 is there with its other rows, without 마우스 잠금, and the menu's
    // row for it names none.
    await tester.tap(find.byKey(const Key('expand-session-toolbar')));
    await tester.pumpAndSettle();
    expect(find.byTooltip('설정 · 화질, 입력 방식, 사용안내'), findsOneWidget);
    expect(find.byTooltip(_settingsWithLock), findsNothing);
    await _openMore(tester);
    expect(find.byKey(const Key('android-session-settings')), findsOneWidget);
    expect(find.byKey(const Key('android-session-game-mouse')), findsNothing);
    await _foldMenu(tester);
    // Ctrl+Alt+Shift+Z, as MainActivity says it: not armed, and it takes
    // nothing.
    h.capture.emit('toggle');
    await _settle(tester);
    expect(h.capture.engages, 0);
    expect(h.capture.calls, isNot(contains('key:true')));
    final mouse = await _hover(tester);
    expect(h.sent('pointer.hold'), [true]);
    final at = _picture(tester) + const Offset(40, 10);
    await mouse.moveTo(at);
    await mouse.down(at);
    await _settle(tester);
    await mouse.up();
    await _settle(tester);
    expect(h.sent('pointer.hold'), [true], reason: 'once, to the end');
    expect(h.heldSteps, [(38, true, 0)]);
    expect(h.held.calls, isEmpty, reason: 'the Host has said nothing yet');
    expect(find.byKey(const Key('game-mouse-dialog')), findsNothing);
    await _close(tester);
  });

  for (final hold in [false, true]) {
    testWidgets('pointer-keep-v1: the mouse is kept from the edges of the '
        'screen from the first picture to the end, the question before '
        'leaving included (pointer-hold-v1: $hold)', (tester) async {
      const screen = Rect.fromLTRB(0, 0, 1080, 2400);
      final h = await _open(tester, hold: hold);
      expect(h.held.keeps, [screen]);
      final mouse = await _hover(tester);
      await mouse.moveTo(_picture(tester) + const Offset(40, 0));
      await _settle(tester);
      expect(h.inputs.last['event'], 'move');
      // The question is answered with the same pointer, and the stream goes on.
      await tester.binding.handlePopRoute();
      await _settle(tester);
      expect(find.text('연결을 끊을까요?'), findsOneWidget);
      expect(h.held.keeps, [screen]);
      await tester.tap(find.text('취소'));
      await _settle(tester);
      await tester.pump(const Duration(milliseconds: 500));
      expect(find.text('연결을 끊을까요?'), findsNothing);
      expect(h.held.keeps, [screen]);
      // The end of the session: the pointer is Android's again.
      await _close(tester);
      expect(h.held.keeps, [screen, null]);
    });
  }

  testWidgets('pointer-keep-v1: the pointer stays out of a camera cutout, on '
      'whichever side it is', (tester) async {
    DisplayFeature cutout(Rect bounds) => DisplayFeature(
      bounds: bounds,
      type: DisplayFeatureType.cutout,
      state: DisplayFeatureState.unknown,
    );
    tester.view.displayFeatures = [
      cutout(const Rect.fromLTRB(150, 0, 210, 40)),
    ];
    final h = await _open(tester, hold: true);
    expect(h.held.keeps.last, const Rect.fromLTRB(0, 120, 1080, 2400));
    tester.view.physicalSize = const Size(2400, 1080);
    tester.view.displayFeatures = [
      cutout(const Rect.fromLTRB(0, 150, 40, 210)),
    ];
    await _settle(tester);
    expect(h.held.keeps.last, const Rect.fromLTRB(120, 0, 2400, 1080));
    // The other way round: the same size, another side.
    tester.view.displayFeatures = [
      cutout(const Rect.fromLTRB(760, 150, 800, 210)),
    ];
    await _settle(tester);
    expect(h.held.keeps.last, const Rect.fromLTRB(0, 0, 2280, 1080));
    await _close(tester);
    expect(h.held.keeps.last, isNull);
  });

  testWidgets('A button held as the pointer comes back from a game stays one '
      'press: Flutter\'s own hover before it is no release', (tester) async {
    final h = await _open(tester, hold: true);
    final mouse = await _hover(tester);
    await _game(tester, h, mouse);
    expect(h.held.takes, 1);
    h.held.buttons(2);
    await _settle(tester);
    expect(h.buttons, [_bare('right', true)]);
    // The game shows its cursor: the pointer is the ordinary one again, and
    // the first thing it says is that the button is down, at another place.
    await _word(tester, h, movement: false);
    expect(h.held.letGos, 1);
    final at = _picture(tester) + const Offset(60, 20);
    await tester.sendEventToBinding(
      PointerHoverEvent(
        kind: PointerDeviceKind.mouse,
        device: 1,
        position: at,
        synthesized: true,
      ),
    );
    await tester.sendEventToBinding(
      PointerDownEvent(
        kind: PointerDeviceKind.mouse,
        device: 1,
        pointer: 900,
        buttons: kSecondaryMouseButton,
        position: at,
      ),
    );
    await _settle(tester);
    expect(h.buttons, hasLength(1), reason: 'still the one press');
    await tester.sendEventToBinding(
      PointerUpEvent(
        kind: PointerDeviceKind.mouse,
        device: 1,
        pointer: 900,
        position: at,
      ),
    );
    await _settle(tester);
    expect(
      [for (final b in h.buttons) (b['button'], b['down'])],
      [('right', true), ('right', false)],
    );
    // Let go of on the way: the pointer's own first word says so.
    await _game(tester, h, mouse);
    h.held.buttons(1);
    await _settle(tester);
    await _word(tester, h, movement: false);
    await tester.sendEventToBinding(
      PointerHoverEvent(
        kind: PointerDeviceKind.mouse,
        device: 1,
        position: at,
      ),
    );
    await _settle(tester);
    expect(
      [for (final b in h.buttons.skip(2)) (b['button'], b['down'])],
      [('left', true), ('left', false)],
    );
    await _close(tester);
  });

  testWidgets('pointer-hold-v1: places while the application takes places; '
      'the pointer is taken by itself when it takes movement and given back '
      'by itself', (tester) async {
    final h = await _open(tester, hold: true);
    expect(h.session.captured, isTrue);
    final at = _picture(tester);
    final mouse = await _hover(tester);
    expect(h.sent('pointer.hold'), [true]);
    await _word(tester, h, movement: false);
    await mouse.moveTo(at + const Offset(60, 0));
    await _settle(tester);
    expect(h.held.calls, isEmpty);
    expect(h.sent('cursor.compose'), isEmpty);
    expect(h.inputs.last['event'], 'move');
    expect(h.inputs.last.keys, containsAll(['x', 'y']));
    expect(find.byKey(const Key('android-remote-cursor')), findsOneWidget);

    // The game hides its cursor: nothing is asked of the person.
    await _game(tester, h, mouse);
    expect(h.held.calls, ['take']);
    expect(h.sent('cursor.compose'), [true]);
    expect(find.byKey(const Key('android-remote-cursor')), findsNothing);
    expect(find.byKey(const Key('game-mouse-dialog')), findsNothing);
    final before = h.inputs.length;
    _nativeInput(tester, h, {
      'type': 'input',
      'event': 'moveRelative',
      'dx': 5,
      'dy': -3,
    });
    _nativeInput(tester, h, {'type': 'input', 'event': 'wheel', 'delta': -120});
    await _settle(tester);
    // The buttons come as a mask: the first one says what is down already.
    for (final mask in [0, 1, 1 | 16, 16, 0]) {
      h.held.buttons(mask);
    }
    await _settle(tester);
    expect(h.inputs.skip(before), [
      {'type': 'input', 'event': 'moveRelative', 'dx': 5, 'dy': -3},
      {'type': 'input', 'event': 'wheel', 'delta': -120},
      _bare('left', true),
      _bare('x2', true),
      _bare('left', false),
      _bare('x2', false),
    ]);

    // The game shows its cursor again: the pointer is Android's, and places
    // go from its next movement.
    await _word(tester, h, movement: false);
    expect(h.held.calls, ['take', 'letGo']);
    expect(h.sent('cursor.compose'), [true, false]);
    await mouse.moveTo(at + const Offset(90, 20));
    await _settle(tester);
    expect(h.inputs.last['event'], 'move');
    expect(h.inputs.last.keys, containsAll(['x', 'y']));
    await mouse.down(at + const Offset(90, 20));
    await _settle(tester);
    await mouse.up();
    await _settle(tester);
    final click = h.buttons.skip(h.buttons.length - 2).toList();
    expect([for (final e in click) e['down']], [true, false]);
    expect(click.every((e) => e['x'] is double && e['y'] is double), isTrue);
    expect(h.held.calls, ['take', 'letGo']);
    // What the server's records show of it: asked, the Host's words (1 its
    // USB mouse, 3 with movement), Android's answer.
    expect(h.heldSteps, [
      (38, true, 0),
      (39, true, 1),
      (39, true, 3),
      (40, true, 0),
      (39, true, 1),
    ]);
    await _close(tester);
  });

  testWidgets('pointer-hold-v1: a press goes on over the change both ways: '
      'not let go of by it, not pressed twice, let go of once', (tester) async {
    final h = await _open(tester, hold: true);
    final at = _picture(tester);
    // The right button turns the game's view: pressed on the ordinary
    // pointer, and the game hides its cursor with it.
    final mouse = await _hover(tester, buttons: kSecondaryMouseButton);
    await mouse.down(at);
    await _settle(tester);
    expect(h.buttons, hasLength(1));
    expect(h.buttons.single, containsPair('button', 'right'));
    expect(h.buttons.single, containsPair('down', true));
    expect(h.buttons.single.keys, containsAll(['x', 'y']));
    h.held.gate = Completer<void>();
    await _game(tester, h, mouse);
    expect(h.held.calls, ['take']);
    // Android cancels the press while it gives the pointer away.
    await mouse.cancel();
    await _settle(tester);
    expect(h.buttons, hasLength(1), reason: 'the cancel is no release');
    h.held.gate!.complete();
    h.held.gate = null;
    await _settle(tester);
    expect(h.sent('cursor.compose'), [true]);
    h.held.buttons(2);
    await _settle(tester);
    expect(h.buttons, hasLength(1), reason: 'the same press, not a second');
    h.held.buttons(0);
    await _settle(tester);
    expect(h.buttons, hasLength(2));
    expect(h.buttons.last, _bare('right', false));

    // The other way: pressed in the capture, and the game shows its cursor
    // with the button still down.
    h.held.buttons(2);
    await _settle(tester);
    expect(h.buttons.last, _bare('right', true));
    await _word(tester, h, movement: false);
    expect(h.held.calls, ['take', 'letGo']);
    expect(h.buttons, hasLength(3), reason: 'letting the pointer go lets go '
        'of no button');
    // Android gives the press again with the mouse's next movement.
    await mouse.down(at + const Offset(20, 0));
    await _settle(tester);
    expect(h.buttons, hasLength(3), reason: 'the desktop holds it already');
    expect(h.inputs.last['event'], 'move', reason: 'its place still goes');
    await mouse.up();
    await _settle(tester);
    expect(h.buttons, hasLength(4));
    expect(h.buttons.last, containsPair('button', 'right'));
    expect(h.buttons.last, containsPair('down', false));
    expect(h.buttons.last.keys, containsAll(['x', 'y']));

    // Let go of while Android had the pointer on its way (that makes no
    // event): the first event that shows it lets go on the desktop. A side
    // button shows nothing afterwards and is let go of at once.
    await _game(tester, h, mouse);
    expect(h.held.takes, 2);
    h.held.buttons(1 | 8);
    await _settle(tester);
    expect(h.buttons.skip(4), [_bare('left', true), _bare('x1', true)]);
    await _word(tester, h, movement: false);
    expect(h.buttons.skip(6), [_bare('x1', false)]);
    await mouse.moveTo(at + const Offset(40, 0));
    await _settle(tester);
    expect(h.buttons.skip(7), [_bare('left', false)]);
    await mouse.moveTo(at + const Offset(50, 0));
    await _settle(tester);
    expect(h.buttons, hasLength(8));
    await _close(tester);
  });

  testWidgets('pointer-hold-v1: Back gives the pointer back until the next '
      'press on the picture: the mouse reaches the menu, and that press '
      'reaches the desktop', (tester) async {
    final h = await _open(tester, hold: true);
    final at = _picture(tester);
    final mouse = await _hover(tester);
    await _game(tester, h, mouse);
    expect(h.held.calls, ['take']);
    await _back(tester);
    expect(h.held.calls, ['take', 'letGo']);
    expect(h.sent('cursor.compose'), [true, false]);
    expect(find.text('연결을 끊을까요?'), findsNothing, reason: 'nothing else');
    // Moving the mouse takes nothing, however long.
    await mouse.moveTo(at + const Offset(30, 0));
    await tester.pump(const Duration(seconds: 3));
    await _settle(tester);
    expect(h.held.takes, 1);
    // The app's own button and its menu, with the mouse.
    final bubble = tester.getCenter(
      find.byKey(const Key('expand-session-toolbar')),
    );
    await mouse.moveTo(bubble);
    await mouse.down(bubble);
    await mouse.up();
    await tester.pumpAndSettle();
    expect(find.byKey(const Key('session-command-bar')), findsOneWidget);
    await _foldMenu(tester);
    // Back with nothing held is Back again.
    await _back(tester);
    expect(find.text('연결을 끊을까요?'), findsOneWidget);
    await tester.tap(find.text('취소'));
    await _settle(tester);
    expect(h.held.takes, 1);
    // A press on the picture: the desktop's, and the pointer the app's again.
    final presses = h.buttons.length;
    await mouse.moveTo(at);
    await mouse.down(at);
    await _settle(tester);
    expect(h.held.takes, 2);
    expect(h.buttons, hasLength(presses + 1), reason: 'the press is not eaten');
    expect(h.buttons.last, containsPair('down', true));
    expect(h.buttons.last.keys, containsAll(['x', 'y']));
    // Android cancels it as it gives the pointer; the capture says its end.
    await mouse.cancel();
    await _settle(tester);
    expect(h.buttons, hasLength(presses + 1));
    h.held.buttons(0);
    await _settle(tester);
    expect(h.buttons.last, _bare('left', false));
    // The game shows its cursor and hides it again: Back's hold is over
    // with the capture it ended.
    await _back(tester);
    expect(h.held.letGos, 2);
    await _word(tester, h, movement: false);
    await _game(tester, h, mouse);
    expect(h.held.takes, 3);
    await _close(tester);
  });

  testWidgets('pointer-hold-v1: a finger, the app\'s menu and another app in '
      'front end the capture, and it comes back by itself', (tester) async {
    addTearDown(
      () => tester.binding.handleAppLifecycleStateChanged(
        AppLifecycleState.resumed,
      ),
    );
    final h = await _open(tester, hold: true);
    final at = _picture(tester);
    final mouse = await _hover(tester);
    await _game(tester, h, mouse);
    expect(h.held.calls, ['take']);

    // A finger on the picture: Android's pointer is back for the hand.
    final finger = await tester.startGesture(at + const Offset(0, 60));
    await _settle(tester);
    expect(h.held.calls, ['take', 'letGo']);
    expect(h.sent('cursor.compose'), [true, false]);
    await mouse.moveTo(at + const Offset(20, 0));
    await _settle(tester);
    expect(h.held.takes, 1, reason: 'not under the finger');
    await finger.up();
    await tester.pump(const Duration(seconds: 2));
    expect(h.held.takes, 1, reason: 'the hand has it until the mouse is used');
    await mouse.moveTo(at + const Offset(40, 0));
    await _settle(tester);
    expect(h.held.takes, 2);

    // The app's menu, opened with a finger: the mouse is the menu's.
    await tester.tap(find.byKey(const Key('expand-session-toolbar')));
    await tester.pumpAndSettle();
    expect(find.byKey(const Key('session-command-bar')), findsOneWidget);
    expect(h.held.letGos, 2);
    await mouse.moveTo(at + const Offset(60, 0));
    await _settle(tester);
    expect(h.held.takes, 2);
    await _foldMenu(tester);
    // The next press on the picture is the desktop's, and the pointer is
    // the app's again. (A real session takes its input back when the menu
    // closes and the pointer with it; that rule reads the real clock, which
    // a test does not move.)
    var presses = h.buttons.length;
    await mouse.down(at);
    await _settle(tester);
    expect(h.held.takes, 3);
    expect(h.buttons, hasLength(presses + 1));
    expect(h.buttons.last, containsPair('down', true));
    await mouse.cancel();
    h.held.buttons(0);
    await _settle(tester);
    expect(h.buttons.last, _bare('left', false));

    // Another app's window over this one: the input is let go of, the
    // pointer with it, and nothing stays down.
    h.held.buttons(1);
    await _settle(tester);
    expect(h.buttons.last, _bare('left', true));
    presses = h.buttons.length;
    tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.inactive);
    await _settle(tester);
    expect(h.held.letGos, 3);
    expect(h.session.captured, isFalse);
    tester.binding.handleAppLifecycleStateChanged(AppLifecycleState.resumed);
    await _settle(tester);
    await mouse.down(at);
    await _settle(tester);
    expect(h.held.takes, 4);
    expect(h.buttons.length, presses + 1, reason: 'one new press, and no '
        'release of what the Host let go of itself');
    await mouse.cancel();
    h.held.buttons(0);
    await _settle(tester);
    await _close(tester);
  });

  testWidgets('pointer-hold-v1: Android taking the pointer back and the '
      'mouse leaving leave no button down; the pointer is asked for again',
      (tester) async {
    final h = await _open(tester, hold: true);
    final at = _picture(tester);
    final mouse = await _hover(tester);
    await _game(tester, h, mouse);
    expect(h.held.calls, ['take']);
    // A system window took the pointer away.
    h.held.lost('focus');
    await tester.pump(const Duration(milliseconds: 100));
    expect(h.sent('cursor.compose'), [true, false]);
    expect(h.held.calls, ['take'], reason: 'Android let go of it itself');
    await tester.pump(const Duration(milliseconds: 200));
    await _settle(tester);
    expect(h.held.calls, ['take', 'take'], reason: 'asked again by itself');
    expect(h.sent('cursor.compose'), [true, false, true]);

    // The last mouse leaves with a button down.
    h.held.buttons(1);
    await _settle(tester);
    expect(h.buttons.last, _bare('left', true));
    h.capture.plug(false);
    await _settle(tester);
    expect(h.held.calls, ['take', 'take', 'letGo']);
    expect(h.buttons.last, _bare('left', false));
    final sent = h.buttons.length;
    await tester.pump(const Duration(seconds: 2));
    expect(h.held.takes, 2, reason: 'nothing to take without a mouse');
    h.capture.plug(true);
    await _settle(tester);
    expect(h.held.takes, 2);
    await mouse.moveTo(at + const Offset(20, 0));
    await _settle(tester);
    expect(h.held.takes, 3, reason: 'its first event takes the pointer again');
    expect(h.buttons, hasLength(sent));
    await _close(tester);
  });

  testWidgets('pointer-hold-v1: after a break the Host is asked again and '
      'nothing is taken before its new word', (tester) async {
    final h = await _open(tester, hold: true, resume: true);
    final at = _picture(tester);
    final mouse = await _hover(tester);
    await _game(tester, h, mouse);
    h.held.buttons(1);
    await _settle(tester);
    expect(h.held.calls, ['take']);
    expect(h.buttons, [_bare('left', true)]);
    // The Host is away (its network, a server update): it lets go of the
    // pointer and of every button itself.
    h.socket.incoming.add(
      jsonEncode({'type': 'session.resuming', 'sessionId': 'android-session'}),
    );
    await _settle(tester);
    expect(h.session.resuming, isTrue);
    expect(h.held.calls, ['take', 'letGo']);
    await mouse.moveTo(at + const Offset(20, 0));
    await _settle(tester);
    h.socket.incoming.add(
      jsonEncode({
        'type': 'session.resumed',
        'sessionId': 'android-session',
        'token': 'B' * 43,
        'graceMs': 15000,
      }),
    );
    await _settle(tester);
    expect(h.session.resuming, isFalse);
    expect(h.sent('pointer.hold'), [true, true], reason: 'said again');
    await mouse.moveTo(at + const Offset(40, 0));
    await tester.pump(const Duration(seconds: 2));
    await _settle(tester);
    expect(h.held.takes, 1, reason: 'the word from before the break is over');
    expect(h.buttons, [_bare('left', true)], reason: 'no release of a button '
        'the Host let go of');
    await _game(tester, h, mouse);
    expect(h.held.takes, 2);
    await _close(tester);
  });

  testWidgets('pointer-hold-v1: a connection made anew asks its Host at the '
      'mouse\'s first event there, and takes nothing before that Host\'s '
      'word', (tester) async {
    final h = await _open(tester, hold: true);
    final at = _picture(tester);
    final mouse = await _hover(tester);
    await _game(tester, h, mouse);
    expect(h.held.calls, ['take']);
    // The relay socket ends without a reason: a quiet reconnect.
    unawaited(h.socket.incoming.close());
    await tester.pump(const Duration(milliseconds: 50));
    expect(h.held.calls, ['take', 'letGo']);
    await tester.pump(const Duration(seconds: 1));
    await tester.pump(const Duration(milliseconds: 100));
    expect(h.connects, 2);
    await _frame(tester, h);
    expect(h.socket.sent.where((m) => m['type'] == 'pointer.hold'), isEmpty);
    await mouse.moveTo(at + const Offset(60, 0));
    await tester.pump(const Duration(seconds: 2));
    await _settle(tester);
    expect(
      h.socket.sent.where((m) => m['type'] == 'pointer.hold'),
      [
        {'type': 'pointer.hold', 'on': true},
      ],
    );
    expect(h.held.takes, 1);
    await _game(tester, h, mouse);
    expect(h.held.takes, 2);
    await _close(tester);
  });

  testWidgets('pointer-hold-v1: a refused capture leaves an ordinary pointer '
      'and is said once in the session, in one line', (tester) async {
    final h = await _open(tester, hold: true);
    final at = _picture(tester);
    final mouse = await _hover(tester);
    h.held.answer = HeldMouseAnswer.refused;
    await _game(tester, h, mouse);
    expect(h.held.calls, ['take']);
    const said = '마우스를 잡지 못해 일반 포인터로 써요';
    expect(find.text(said), findsOneWidget);
    expect(h.sent('cursor.compose'), isEmpty);
    expect(find.byKey(const Key('android-remote-cursor')), findsOneWidget);
    // The mouse goes on with places.
    await mouse.moveTo(at + const Offset(30, 0));
    await _settle(tester);
    expect(h.inputs.last['event'], 'move');
    await mouse.down(at + const Offset(30, 0));
    await _settle(tester);
    await mouse.up();
    await _settle(tester);
    expect([for (final e in h.buttons) e['down']], [true, false]);
    expect(h.buttons.every((e) => e['x'] is double && e['y'] is double), isTrue);
    expect(h.held.takes, 2, reason: 'a press asks again at once');
    // Asked again by itself, ever more seldom, and said no second time.
    await tester.pump(const Duration(seconds: 6));
    await _settle(tester);
    expect(find.text(said), findsNothing);
    final asked = h.held.takes;
    expect(asked, greaterThan(2));
    await tester.pump(const Duration(seconds: 40));
    await _settle(tester);
    expect(h.held.takes, greaterThan(asked));
    expect(find.text(said), findsNothing);
    expect(h.heldSteps.where((step) => step.$1 == 40), [(40, false, 1)]);
    // Android gives it after all: the mouse says movement from there.
    h.held.answer = HeldMouseAnswer.taken;
    await mouse.down(at);
    await _settle(tester);
    expect(h.sent('cursor.compose'), [true]);
    expect(h.heldSteps.where((step) => step.$1 == 40), [
      (40, false, 1),
      (40, true, 0),
    ]);
    await mouse.cancel();
    h.held.buttons(0);
    await _settle(tester);
    expect(h.buttons.last, _bare('left', false));
    await _close(tester);
  });

  testWidgets('pointer-hold-v1: a touchpad that cannot be read is left an '
      'ordinary pointer, and said', (tester) async {
    addTearDown(() => AndroidApplication.touchpad = false);
    final h = await _open(tester, hold: true);
    final at = _picture(tester);
    final mouse = await _hover(tester);
    // Its events are a mouse's: only MainActivity's notice tells them apart.
    AndroidApplication.touchpad = true;
    await _game(tester, h, mouse);
    expect(h.held.calls, ['take']);
    // AndroidGameMouse.kt: the touchpad does not say how large it is.
    h.held.lost('touchpad');
    await _settle(tester);
    expect(find.text('마우스를 잡지 못해 일반 포인터로 써요'), findsOneWidget);
    expect(h.sent('cursor.compose'), [true, false]);
    await mouse.moveTo(at + const Offset(30, 0));
    await mouse.down(at + const Offset(30, 0));
    await _settle(tester);
    await mouse.up();
    await tester.pump(const Duration(seconds: 3));
    await _settle(tester);
    expect(h.held.takes, 1, reason: 'not asked for again with that touchpad');
    expect([for (final e in h.buttons) e['down']], [true, false]);
    expect(h.buttons.every((e) => e['x'] is double), isTrue);
    expect(h.heldSteps.where((step) => step.$1 == 40), [
      (40, true, 0),
      (40, false, 2),
    ]);
    // A mouse beside it is taken as ever.
    AndroidApplication.touchpad = false;
    await mouse.moveTo(at + const Offset(50, 0));
    await _settle(tester);
    expect(h.held.takes, 2);
    await _close(tester);
  });

  testWidgets('Without pointer-hold-v1 nothing changes: the 마우스 잠금 row, '
      'its lock, and no word of the Host is acted on', (tester) async {
    // An older Host or server: relative-mouse-v1 and the cursor in the
    // video, no pointer-hold-v1.
    final h = await _open(tester, compose: true);
    expect(h.session.pointerHold, isFalse);
    final mouse = await _hover(tester);
    await _word(tester, h, movement: true);
    await mouse.moveTo(_picture(tester) + const Offset(30, 0));
    await tester.pump(const Duration(seconds: 2));
    await _settle(tester);
    expect(h.sent('pointer.hold'), isEmpty);
    expect(h.held.calls, isEmpty);
    expect(h.sent('cursor.compose'), isEmpty);
    expect(h.heldSteps, isEmpty);
    await tester.tap(find.byKey(const Key('expand-session-toolbar')));
    await tester.pumpAndSettle();
    expect(find.byTooltip(_settingsWithLock), findsOneWidget);
    await _openMore(tester);
    expect(find.byKey(const Key('android-session-game-mouse')), findsOneWidget);
    expect(await _tileOn(tester), isFalse);
    await _turnOn(tester, h);
    expect(h.capture.engages, 1);
    expect(h.sent('cursor.compose'), [true]);
    expect(h.held.calls, isEmpty);
    await _back(tester);
    expect(h.capture.releases, 1);
    await _close(tester);
  });
}
