// lock-stream-v1 on Android: a local PC whose Windows is locked is connected to
// like any other, and the picture is Windows' own lock screen until the person
// unlocks it there. What is asked for a locked PC, and what the remote view
// leaves alone while the Host says that Windows is locked: sizes, the scale, the
// mouse. The keyboard and the taps reach the sign-in field. A fake relay socket,
// Android's media and a recorded pointer capture: no phone, and nothing here
// locks or unlocks a Windows. The PC's side is in test/lock_stream_test.dart.
import 'dart:convert';

import 'package:flutter/gestures.dart';
import 'package:flutter/material.dart';
import 'package:flutter/services.dart';
import 'package:flutter_test/flutter_test.dart';
import 'package:multitap_client/android/android_app.dart';
import 'package:multitap_client/android/android_held_mouse.dart';
import 'package:multitap_client/android/android_keyboard.dart';
import 'package:multitap_client/android/android_remote.dart';
import 'package:multitap_client/android/android_session_keepalive.dart';
import 'package:multitap_client/android/android_store.dart';
import 'package:multitap_client/android/android_stream_preparation.dart';
import 'package:multitap_client/data/broker_api.dart';
import 'package:multitap_client/data/remote_session.dart';
import 'package:multitap_client/models/stream_options.dart';
import 'package:multitap_client/models/stream_preparation.dart';
import 'package:multitap_client/ui/app_theme.dart';

import '../remote_session_test.dart' show SessionSocket;
import '../track_stream_test.dart' as track;
import 'android_launcher_test.dart' show FakeBroker, MemoryStore, mainButton;
import 'android_session_contract_test.dart' show AndroidNativeFake;
import 'android_stream_preparation_test.dart' show FakeTrackApi;

const _id = 'pc-a1234567-89ab-cdef-8123-0123456789ab';

/// A PC as the list shows it: [locked] with the stream of its lock screen, or
/// as an older Host has it ([older]).
BrokerDesktop _pc({bool locked = false, bool older = false, bool tracks = false}) =>
    BrokerDesktop(
      id: _id,
      name: 'TOWER-PC',
      kind: 'pc',
      description: '',
      os: 'Windows',
      status: older ? 'online' : 'ready',
      canConnect: !older,
      canStream: !older,
      localPcApproved: true,
      lockStream: !older,
      windowsLocked: locked,
      hostConnected: true,
      interactiveSession: !older,
      virtualDisplayReady: !older,
      virtualMonitorControl: !older,
      profileTracks: tracks,
      streamPreparation: older ? StreamPreparation.locked : null,
      display: VirtualDisplayState(
        supported: true,
        activeCount: 1,
        stale: false,
        checkedAt: DateTime.now(),
      ),
      monitors: [
        if (!older) const RemoteMonitor(id: '0', width: 1920, height: 1080),
      ],
    );

/// MainActivity's pointer capture, recorded.
class _Held implements HeldMouseNative {
  final calls = <String>[];
  @override
  Future<HeldMouseAnswer> take() async {
    calls.add('take');
    return HeldMouseAnswer.taken;
  }

  @override
  Future<void> letGo([Offset? at]) async => calls.add('letGo');
  @override
  Future<void> keep(Rect? inside) async {}
  @override
  set onButtons(void Function(int mask)? callback) {}
  @override
  set onLost(void Function(String reason)? callback) {}
  @override
  void dispose() {}
}

class _Harness {
  final socket = SessionSocket();
  final held = _Held();
  late RemoteSession session;
  int connects = 0;

  List<Map<String, dynamic>> sent(String type) => [
    for (final event in socket.sent)
      if (event['type'] == type) event,
  ];
  List<(Object?, Object?)> get sizes => [
    for (final event in sent('stream.resize')) (event['width'], event['height']),
  ];
  List<String> get typed => [
    for (final event in sent('input'))
      if (event['event'] == 'text')
        event['text'] as String
      else if (event['event'] == 'key')
        '${(event['vk'] as int).toRadixString(16)}${event['down'] == true ? '↓' : '↑'}',
  ];
  List<Map<String, dynamic>> get buttons => [
    for (final event in sent('input'))
      if (event['event'] == 'button') event,
  ];
}

Future<void> _settle(WidgetTester tester) async {
  for (var i = 0; i < 8; i++) {
    await tester.pump(const Duration(milliseconds: 20));
  }
}

Future<void> _say(WidgetTester tester, _Harness h, Map<String, Object?> word) async {
  h.socket.incoming.add(jsonEncode(word));
  await _settle(tester);
}

Future<void> _lock(WidgetTester tester, _Harness h, String state) => _say(
  tester,
  h,
  {'type': 'stream.lock', 'sessionId': 'android-session', 'state': state},
);

/// The remote view of one connection, its first picture 540x1200: this phone's
/// own size. [before]: what the Host says of the lock before that picture.
Future<_Harness> _open(
  WidgetTester tester, {
  String? before,
  bool granted = true,
  bool hold = false,
  bool localPc = false,
  bool noConsole = false,
  bool two = false,
  Size picture = const Size(540, 1200),
}) async {
  tester.view.physicalSize = const Size(1080, 2400);
  tester.view.devicePixelRatio = 3;
  addTearDown(tester.view.reset);
  AndroidNativeFake().install();
  addTearDown(AndroidNativeFake.uninstall);
  final h = _Harness();
  await tester.pumpWidget(
    MaterialApp(
      theme: buildAppTheme(brightness: Brightness.dark),
      home: AndroidRemoteView(
        name: 'TOWER-PC',
        token: 'not-persisted',
        localPc: localPc,
        noConsole: noConsole,
        options: const StreamOptions(),
        density: () async => null,
        settings: const AndroidSessionSettings(
          helpSeen: true,
          touch: AndroidTouchMode.direct,
          screens: {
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
            webSocketUrl: Uri.parse(
              'wss://fixture.invalid/api/v1/sessions/android-session',
            ),
            epochMedia: true,
            viewportProvisioning: true,
            textInput: true,
            lockStream: granted,
            trackPlan: two ? track.plan() : null,
            options: two ? track.options : const StreamOptions(),
            cursor: hold,
            relativeMouse: hold,
            cursorEcho: hold,
            cursorCompose: hold,
            pointerHold: hold,
          );
        },
        sessionFactory: (connection, media, statsSink) =>
            h.session = RemoteSession(
              connection: connection,
              token: 'not-persisted',
              media: two ? track.TrackMedia() : media,
              statsSink: statsSink,
              dialer: (_, _) async => h.socket,
            ),
        pictureBuilder: (_) => const ColoredBox(color: Color(0xFF2B4C6F)),
        heldMouseNative: h.held,
      ),
    ),
  );
  await _settle(tester);
  // Two monitors: no picture is needed of them here.
  if (two) return h;
  if (before != null) await _lock(tester, h, before);
  await _say(tester, h, {
    'type': 'stream.info',
    'codec': 'h264',
    'width': picture.width.round(),
    'height': picture.height.round(),
    'sourceWidth': picture.width.round(),
    'sourceHeight': picture.height.round(),
  });
  h.socket.incoming.add(
    Uint8List(17)
      ..[0] = 1
      ..[1] = 1
      ..setAll(12, [0, 0, 0, 1, 0x65]),
  );
  await _settle(tester);
  await tester.pump(const Duration(seconds: 1));
  expect(h.session.frameReady, isTrue);
  expect(find.byKey(const Key('android-remote-surface')), findsOneWidget);
  return h;
}

Future<void> _turn(WidgetTester tester, Size size) async {
  tester.view.physicalSize = size;
  await tester.pump();
  await tester.pump(const Duration(seconds: 1));
  await _settle(tester);
}

Future<void> _close(WidgetTester tester) async {
  await tester.pumpWidget(const SizedBox.shrink());
  await tester.pump(const Duration(seconds: 1));
}

class _Starts extends FakeBroker {
  _Starts(super.inventory);
  @override
  Future<BrokerPowerResult> requestPower(
    String token,
    String desktopId,
    String action,
  ) async {
    calls.add('power:$action');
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
  setUp(() {
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(
      const MethodChannel('multitap/pen-input'),
      (_) async => null,
    );
    messenger.setMockMethodCallHandler(
      AndroidSessionKeepalive.channel,
      (call) async => call.method == 'start' ? 'started' : true,
    );
  });
  tearDown(() {
    final messenger =
        TestDefaultBinaryMessengerBinding.instance.defaultBinaryMessenger;
    messenger.setMockMethodCallHandler(
      const MethodChannel('multitap/pen-input'),
      null,
    );
    messenger.setMockMethodCallHandler(AndroidStore.channel, null);
    messenger.setMockMethodCallHandler(AndroidSessionKeepalive.channel, null);
  });

  group('Connection', () {
    test('a locked PC connects as it is, without a change of its display', () async {
      final api = FakeTrackApi()
        ..inventory = () async => [_pc(locked: true)];
      await AndroidStreamPreparation(
        api: api,
        authorized: () => true,
      ).connect('qa', _id, const StreamOptions(maxWidth: 1280, maxHeight: 720));
      expect(api.calls, ['inventory', 'connect']);
      expect(api.requested!.monitor, '0');
    });

    test('two outputs of a PC that is locked now come back as one', () async {
      final api = FakeTrackApi()
        ..inventory = () async => [_pc(locked: true)];
      const two = StreamOptions(maxWidth: 1280, maxHeight: 720, monitor: 'all');
      Future<BrokerConnection> connect() => AndroidStreamPreparation(
        api: api,
        authorized: () => true,
      ).connect('qa', _id, two);
      final one = await connect();
      expect(one.trackPlan, isNull);
      expect(api.calls, ['inventory', 'connect']);
      expect(api.requested!.monitor, '0');
      // Unlocked, it has both again.
      api.inventory = () async => [_pc(tracks: true)];
      expect((await connect()).trackPlan!.outputs, hasLength(2));
    });
  });

  group('Launcher', () {
    Future<_Starts> mount(WidgetTester t, BrokerDesktop desktop) async {
      final api = _Starts([desktop]);
      t.view.physicalSize = const Size(360, 800) * 3;
      t.view.devicePixelRatio = 3;
      addTearDown(t.view.reset);
      MemoryStore(
        origin: 'https://fixture.invalid',
        username: 'tester',
        prefs: {'launcher.view': 'cards'},
      ).install();
      await t.pumpWidget(AndroidVdiApp(apiFactory: (_) => api));
      await t.pumpAndSettle();
      await t.enterText(find.byKey(const Key('sign-in-password')), 'synthetic');
      final login = find.byKey(const Key('login-submit'));
      await t.ensureVisible(login);
      await t.tap(login);
      await t.pumpAndSettle();
      return api;
    }

    testWidgets('the card says that it is locked and its button connects', (t) async {
      final api = await mount(t, _pc(locked: true));
      expect(find.text('Windows가 잠겨 있어요'), findsOneWidget);
      expect(find.text('연결한 뒤 잠금을 해제하세요.'), findsOneWidget);
      await t.ensureVisible(mainButton(_id));
      await t.tap(mainButton(_id));
      await t.pump(const Duration(milliseconds: 400));
      final agree = find.byKey(const Key('confirm-connect-$_id'));
      if (agree.evaluate().isNotEmpty) {
        await t.tap(agree);
        await t.pump(const Duration(milliseconds: 400));
      }
      await _settle(t);
      expect(api.calls.where((call) => call == 'connect'), hasLength(1));
      expect(find.byType(AndroidRemoteView), findsOneWidget);
      await _close(t);
    });
  });

  group('Stream', () {
    // Two monitors end with the lock. One goes on over it: its end is a
    // sign-out, or a lock screen that asks for Ctrl+Alt+Del.
    for (final (granted, two) in [(true, true), (true, false), (false, false)]) {
      testWidgets('a stream of ${two ? 2 : 1} that ended: what to do next, '
          '${granted ? 'where the lock screen is streamed' : 'on an older Host'}', (t) async {
        final h = await _open(t, granted: granted, two: two, localPc: true);
        await _say(t, h, {
          'type': 'stream.unavailable',
          'sessionId': 'android-session',
          'reason': 'no_interactive_session',
        });
        await t.pump(const Duration(seconds: 1));
        expect(
          find.text(
            'Windows가 로그아웃됐거나 잠겨 있어요.\n'
            '${two ? '잠겼으면 다시 연결해 잠금을 해제하세요.' : '로컬 PC에서 직접 로그인하세요.'}',
          ),
          findsOneWidget,
        );
        await _close(t);
      });
    }

    for (final (granted, two) in [(true, true), (true, false), (false, false)]) {
      testWidgets('the same of a VM and ${two ? 2 : 1}, which has its Console too, '
          '${granted ? 'where the lock screen is streamed' : 'on an older Host'}', (t) async {
        final h = await _open(t, granted: granted, two: two);
        await _say(t, h, {
          'type': 'stream.unavailable',
          'sessionId': 'android-session',
          'reason': 'no_interactive_session',
        });
        await t.pump(const Duration(seconds: 1));
        expect(
          find.text(
            'Windows가 로그아웃됐거나 잠겨 있어요.\n'
            '${two ? '다시 연결하거나 Console로 여세요.' : 'Console로 열어 로그인하세요.'}',
          ),
          findsOneWidget,
        );
        await _close(t);
      });
    }

    for (final two in [false, true]) {
      testWidgets('the same of a VM without a Proxmox and ${two ? 2 : 1}: its '
          'Console is the administrator\'s', (t) async {
        final h = await _open(t, two: two, noConsole: true);
        await _say(t, h, {
          'type': 'stream.unavailable',
          'sessionId': 'android-session',
          'reason': 'no_interactive_session',
        });
        await t.pump(const Duration(seconds: 1));
        expect(
          find.text(
            'Windows가 로그아웃됐거나 잠겨 있어요.\n'
            '${two ? '잠겼으면 다시 연결해 잠금을 해제하세요.' : 'Console은 관리자에게 문의하세요.'}',
          ),
          findsOneWidget,
        );
        await _close(t);
      });
    }

    testWidgets('a turned phone asks for its size once Windows is unlocked, '
        'and nothing ends', (tester) async {
      final h = await _open(tester, before: 'locked');
      expect(h.sizes, isEmpty);
      await _turn(tester, const Size(2400, 1080));
      await tester.pump(const Duration(minutes: 11));
      expect(h.sizes, isEmpty);
      await _lock(tester, h, 'unlocked');
      await tester.pump(const Duration(seconds: 2));
      expect(h.sizes, isEmpty);
      await _lock(tester, h, 'ready');
      await tester.pump(const Duration(seconds: 1));
      await _settle(tester);
      expect(h.sizes, [(2400, 1080)]);
      expect(h.session.closed, isFalse);
      expect(h.connects, 1);
      await _close(tester);
    });

    testWidgets('a size refused on the way into the lock is asked for again, '
        'without a word about it', (tester) async {
      final h = await _open(tester);
      await _turn(tester, const Size(2400, 1080));
      expect(h.sizes, hasLength(1));
      final words = find.byType(SnackBar).evaluate().length;
      await _lock(tester, h, 'locked');
      await _say(tester, h, {
        'type': 'stream.resize.failed',
        'requestId': h.sent('stream.resize').single['requestId'],
        'unchanged': true,
        'reason': 'desktop_unavailable',
      });
      await tester.pump(const Duration(seconds: 5));
      expect(h.sizes, hasLength(1));
      expect(h.session.resizeError, isNull);
      expect(find.byType(SnackBar).evaluate(), hasLength(words));
      await _lock(tester, h, 'ready');
      await tester.pump(const Duration(seconds: 1));
      await _settle(tester);
      expect(h.sizes, [(2400, 1080), (2400, 1080)]);
      expect(h.session.closed, isFalse);
      await _close(tester);
    });

    testWidgets('the sign-in field is reached: a tap, the keyboard with nothing '
        'over the picture, and what is typed', (tester) async {
      final h = await _open(tester, before: 'locked');
      // Nothing that this app says lies over the lock screen.
      expect(find.byType(SnackBar), findsNothing);
      expect(find.byType(Dialog), findsNothing);
      await tester.tapAt(
        tester.getCenter(find.byKey(const Key('android-remote-surface'))),
      );
      // A tap is a click once no second one follows it.
      await tester.pump(const Duration(milliseconds: 350));
      expect([for (final event in h.buttons) event['down']], [true, false]);
      for (final event in h.buttons) {
        expect(event['x'], closeTo(.5, .02));
        expect(event['y'], closeTo(.5, .02));
      }
      await tester.tap(find.byKey(const Key('android-remote-keyboard-button')));
      await tester.pumpAndSettle();
      final field = tester.widget<TextField>(
        find.byKey(const Key('android-remote-keyboard-field')),
      );
      expect(field.focusNode!.hasFocus, isTrue);
      expect(tester.testTextInput.isVisible, isTrue);
      tester.view.viewInsets = const FakeViewPadding(bottom: 900);
      await tester.pump(const Duration(seconds: 1));
      expect(h.sizes, isEmpty);
      const seed = AndroidTypingBridge.sentinel;
      tester.testTextInput.updateEditingValue(
        const TextEditingValue(
          text: '${seed}1',
          selection: TextSelection.collapsed(offset: seed.length + 1),
        ),
      );
      await _settle(tester);
      tester.testTextInput.updateEditingValue(
        const TextEditingValue(
          text: '${seed}1\n',
          selection: TextSelection.collapsed(offset: seed.length + 2),
        ),
      );
      await _settle(tester);
      expect(h.typed, ['1', 'd↓', 'd↑']);
      await _close(tester);
    });

    testWidgets('a mouse that a game has comes back at the lock screen and '
        'clicks there', (tester) async {
      final h = await _open(tester, hold: true);
      final at = tester.getCenter(
        find.byKey(const Key('android-remote-surface')),
      );
      final mouse = await tester.createGesture(kind: PointerDeviceKind.mouse);
      await mouse.addPointer(location: at);
      addTearDown(mouse.removePointer);
      await mouse.moveTo(at + const Offset(8, 0));
      await _settle(tester);
      Future<void> game() async {
        await _say(tester, h, {
          'type': 'pointer.held',
          'device': true,
          'movement': true,
          'x': .5,
          'y': .5,
          'left': 0,
          'top': 0,
          'right': 1,
          'bottom': 1,
        });
        await mouse.moveBy(const Offset(1, 0));
        await tester.pump(AndroidHeldMouse.settle);
        await _settle(tester);
      }

      await game();
      expect(h.held.calls, ['take']);
      await _lock(tester, h, 'locked');
      expect(h.held.calls, ['take', 'letGo']);
      final asked = h.sent('pointer.hold').length;
      // The word from before the lock is over.
      await mouse.moveBy(const Offset(4, 0));
      await tester.pump(const Duration(seconds: 2));
      await _settle(tester);
      expect(h.held.calls, ['take', 'letGo']);
      final before = h.buttons.length;
      await mouse.down(at);
      await _settle(tester);
      await mouse.up();
      await _settle(tester);
      final pressed = h.buttons.skip(before).toList();
      expect([for (final event in pressed) event['down']], [true, false]);
      expect(pressed.first.containsKey('x'), isTrue);
      await _lock(tester, h, 'ready');
      expect(h.sent('pointer.hold').length, asked + 1);
      expect(h.sent('pointer.hold').last['on'], isTrue);
      await game();
      expect(h.held.calls, ['take', 'letGo', 'take']);
      await _close(tester);
    });
  });
}
